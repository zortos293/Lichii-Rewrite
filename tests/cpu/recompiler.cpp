#include <array>
#include <filesystem>
#include <random>
#include <string_view>

#include <catch2/catch_test_macros.hpp>

#include "cpu/core/process.hpp"
#include "cpu/snx/bridge.h"
#include "cpu/testing/a64.hpp"
#include "cpu/testing/guest.hpp"

namespace lichii::test {
namespace {

using namespace a64;
constexpr u64 kBase = 0x800'0000;

struct Program {
    GuestMemory memory;
    ScriptedHost host;
    std::unique_ptr<cpu::RecompiledProcess> process;

    Program() { memory.Commit(kBase, 0x8000); }

    void Create(cpu::Model model, std::span<const u64> entries = {}) {
        const std::array modules{cpu::CodeImage{kBase, 0x4000, entries}};
        auto result = cpu::RecompiledProcess::Create({model, cpu::Isa::A64, memory.arena(), modules});
        INFO((result ? "" : result.error()));
        REQUIRE(result);
        process = std::move(*result);
    }

    u64 Run(u64 pc) {
        cpu::Registers registers{.sp = kBase + 0x8000, .pc = pc};
        process->NewThread(host)->Run(registers);
        return registers.x[0];
    }
};
} // namespace

TEST_CASE("The bridge refuses an incompatible CPU before reading its images", "[cpu]") {
    LxSnxConfig config{};
    config.abi = LX_SNX_ABI - 1;
    std::array<char, 128> message{};
    CHECK(lx_snx_code_new(&config, message.data(), message.size()) == nullptr);
    CHECK(std::string_view(message.data()).contains("ABI"));
}

TEST_CASE("Only valid code reaches the recompiler", "[cpu]") {
    GuestMemory memory;
    std::array modules{cpu::CodeImage{kBase, 0x1000, {}}};
    cpu::ProcessConfig config{cpu::Model::CortexA57, cpu::Isa::A32, memory.arena(), modules};
    CHECK_FALSE(cpu::Process::Create(config));
    config.isa = cpu::Isa::A64;
    config.arena.address_bits = 31;
    CHECK_FALSE(cpu::Process::Create(config));
    config.arena = memory.arena();
    const std::array seeds{kBase + 0x1000};
    modules[0].entries = seeds;
    CHECK_FALSE(cpu::Process::Create(config));
    modules[0] = {GuestMemory::kSize - 4096, 8192, {}};
    CHECK_FALSE(cpu::Process::Create(config));
}

TEST_CASE("JIT and ahead-of-time code both select the guest's ISA extensions", "[cpu]") {
    for (bool ahead : {false, true}) {
        for (auto model : {cpu::Model::CortexA57, cpu::Model::CortexA78C}) {
            CAPTURE(ahead, model);
            Program program;
            // MOVI vectors of 3, 5 and 0; UDOT v0.4s, v1.16b, v2.16b; FMOV w0, s0.
            program.memory.Write(kBase, {0x4f00e461, 0x4f00e4a2, 0x4f00e400, 0x6e829420, 0x1e260000, Svc(0)});
            program.Create(model, std::array{kBase});
            if (ahead)
                REQUIRE(program.process->CompileAhead());
            const u64 result = program.Run(kBase);
            if (model == cpu::Model::CortexA57) {
                REQUIRE(program.host.exception);
                CHECK(program.host.exception->kind == cpu::Exception::Kind::UndefinedInstruction);
                CHECK(program.host.exception->address == kBase + 12);
            } else {
                CHECK_FALSE(program.host.exception);
                CHECK(result == 60);
                CHECK(program.process->GetStats().misses == (ahead ? 0 : 1));
                CHECK(program.Run(kBase) == 60);
                CHECK(program.process->GetStats().misses == (ahead ? 0 : 1));
            }
        }
    }
}

TEST_CASE("SM4EKEY, SM4E and EL0 MRS DAIF trap at the faulting instruction", "[cpu]") {
    for (bool ahead : {false, true}) {
        for (auto model : {cpu::Model::CortexA57, cpu::Model::CortexA78C}) {
            for (u32 word : {0xce62c820U, 0xcec08403U, 0xd53b4223U}) {
                CAPTURE(ahead, model, word);
                Program program;
                program.memory.Write(kBase, {Movz(3, 7), word, Movz(3, 9), Svc(0)});
                program.Create(model, std::array{kBase});
                if (ahead)
                    REQUIRE(program.process->CompileAhead());
                for (int run = 0; run < 2; ++run) {
                    CAPTURE(run);
                    program.host.exception.reset();
                    cpu::Registers registers{.pc = kBase};
                    program.process->NewThread(program.host)->Run(registers);
                    REQUIRE(program.host.exception);
                    CHECK(program.host.exception->kind == cpu::Exception::Kind::UndefinedInstruction);
                    CHECK(program.host.exception->address == kBase + 4);
                    CHECK(program.host.exception->detail == word);
                    CHECK(registers.pc == kBase + 4);
                    CHECK(registers.x[3] == 7);
                }
            }
        }
    }
}

TEST_CASE("Published code, a JIT miss and a patched callee share one dispatch table", "[cpu]") {
    Program program;
    program.memory.Write(kBase, {0xa9bf7bfd, BranchLink(15), AddImmediate(0, 0, 1), 0xa8c17bfd, Svc(0)});
    program.memory.Write(kBase + 64, {Movz(0, 7), kReturn});
    program.memory.Write(kBase + 128, {Movz(0, 9), Svc(0)});
    program.Create(cpu::Model::CortexA78C, std::array{kBase, kBase});
    REQUIRE(program.process->CompileAhead());
    CHECK(program.Run(kBase) == 8);
    CHECK(program.process->GetStats().misses == 0);
    CHECK(program.Run(kBase + 128) == 9);
    CHECK(program.process->GetStats().misses == 1);
    program.memory.Write(kBase + 64, {Movz(0, 42)});
    program.process->Invalidate(kBase + 64, 4);
    CHECK(program.Run(kBase) == 43);
    CHECK_FALSE(program.host.exception);
}

TEST_CASE("A different startup patch invalidates the previous launch's cached code", "[cpu]") {
    const auto path =
        std::filesystem::temp_directory_path() / ("lichii-cpu-" + std::to_string(std::random_device{}()));
    REQUIRE(std::filesystem::create_directory(path));
    GuestMemory memory;
    memory.Commit(kBase, 0x4000);
    const std::array modules{cpu::CodeImage{kBase, 0x4000, {}}};
    for (auto [value, cached] :
         std::array{std::pair{5U, false}, std::pair{5U, true}, std::pair{42U, false}}) {
        memory.Write(kBase, {Movz(0, value), Svc(0)});
        auto process =
            cpu::Process::Create({cpu::Model::CortexA57, cpu::Isa::A64, memory.arena(), modules, path});
        REQUIRE(process);
        ScriptedHost host;
        cpu::Registers r{.pc = kBase};
        (*process)->NewThread(host)->Run(r);
        REQUIRE_FALSE(host.exception);
        CHECK(r.x[0] == value);
        CHECK(((*process)->GetStats().cached != 0) == cached);
    }
    CHECK(std::filesystem::file_size(path / "jit.cache") > 0);
    std::filesystem::remove_all(path);
}

TEST_CASE("An external tail branch polls before executing its target", "[cpu]") {
    constexpr i32 kGap = 0x200000;
    GuestMemory memory;
    memory.Commit(kBase, 0x4000);
    memory.Commit(kBase + kGap, 0x4000);
    memory.Write(kBase, {Movz(1, 9), Svc(0)});
    memory.Write(kBase + kGap, {ReadCounter(0), Branch(-kGap / 4 - 1)});
    const std::array modules{cpu::CodeImage{kBase, 0x4000, {}}, cpu::CodeImage{kBase + kGap, 0x4000, {}}};
    auto process = cpu::Process::Create({cpu::Model::CortexA57, cpu::Isa::A64, memory.arena(), modules});
    REQUIRE(process);
    ScriptedHost host;
    const auto thread = (*process)->NewThread(host);
    cpu::Registers r{.pc = kBase};
    thread->Run(r);
    REQUIRE(r.x[1] == 9);
    host.ticks = [&] {
        thread->RequestPoll();
        return 42;
    };
    host.poll = [](cpu::Registers&) { return cpu::Next::Exit; };
    r = {.pc = kBase + kGap};
    thread->Run(r);
    CHECK(host.polls == 1);
    CHECK(r.pc == kBase);
    CHECK(r.x[0] == 42);
    CHECK(r.x[1] == 0);
}

TEST_CASE("ISB sees a patch to the current function", "[cpu]") {
    Program program;
    constexpr u32 kDsb = 0xd5033f9f;
    constexpr u32 kIsb = 0xd5033fdf;
    program.memory.Write(kBase, {Store(1, 2), InvalidateLine(2), kDsb, kIsb, Movz(0, 1), Svc(0)});
    program.Create(cpu::Model::CortexA57);
    cpu::Registers r{.x = {0, u64{Svc(0)} << 32 | Movz(0, 42), kBase + 16}, .pc = kBase};
    program.process->NewThread(program.host)->Run(r);
    REQUIRE_FALSE(program.host.exception);
    CHECK(r.x[0] == 42);
}
} // namespace lichii::test
