#include "cpu/images/registry.hpp"

#include <array>
#include <chrono>
#include <filesystem>
#include <random>
#include <semaphore>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "cpu/core/process.hpp"
#include "cpu/testing/a64.hpp"
#include "cpu/testing/guest.hpp"

namespace lichii::test {
namespace {

using namespace cpu;
using namespace a64;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

constexpr u64 kBase = 0x800'0000;
constexpr u64 kPage = 4096;

struct Directory {
    fs::path path = fs::temp_directory_path() / ("lichii-images-" + std::to_string(std::random_device{}()));

    Directory() { REQUIRE(fs::create_directory(path)); }
    ~Directory() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

struct Guest {
    GuestMemory memory;
    ScriptedHost host;
    std::binary_semaphore offered{0};
    bool accepted{};
    std::unique_ptr<Process> process;
    std::unique_ptr<Thread> thread;

    explicit Guest(const fs::path& directory, std::function<void()> before_publish = {}) {
        memory.Commit(kBase, 68 * kPage);
        const ProcessConfig config{Model::CortexA57, Isa::A64, memory.arena(), {}, directory};
        auto result = RecompiledProcess::Create(config);
        REQUIRE(result);
        auto* core = result->get();
        process = images::Attach(
            std::move(*result), config, [core] { return core->Generation(); },
            [this, core, before_publish](u64 generation, LxSnxModule* module) {
                if (before_publish)
                    before_publish();
                const bool success = core->Publish(generation, module);
                accepted = success;
                offered.release();
                return success;
            });
        thread = process->NewThread(host);
    }

    void Load(u64 pc, u32 value, bool warm, u32 padding = 0) {
        memory.Write(pc, {Movz(0, value), Svc(0), kReturn, padding});
        const std::array entries{pc};
        const auto cached = process->GetStats().cached;
        REQUIRE(process->Map({pc, 16, entries}));
        REQUIRE(process->GetStats().cached == cached + (warm ? 1 : 0));
        REQUIRE(offered.try_acquire_for(20s));
        REQUIRE(accepted);
    }

    void Run(u64 pc, u32 value) {
        Registers registers{.pc = pc};
        thread->Run(registers);
        REQUIRE_FALSE(host.exception);
        REQUIRE(registers.x[0] == value);
        REQUIRE(registers.pc == pc + 8);
    }

    void Remove(u64 pc) {
        process->Unmap(pc);
        Registers registers{.pc = pc};
        thread->Run(registers);
        REQUIRE(host.exception);
        REQUIRE(host.exception->kind == Exception::Kind::InstructionAbort);
        REQUIRE(host.exception->address == pc);
        host.exception.reset();
    }
};

TEST_CASE("64 dynamic images retire, reload from AOT and give their addresses back to the JIT", "[cpu]") {
    Directory directory;
    Guest guest(directory.path);
    for (bool warm : {false, true}) {
        for (u32 i = 0; i < 64; ++i) {
            const u64 pc = kBase + i * kPage;
            guest.Load(pc, i + 1, warm);
            guest.Run(pc, i + 1);
        }
        CHECK_FALSE(guest.process->Map({kBase + 64 * kPage, 16, {}}));
        CHECK_FALSE(guest.process->Map({kBase, 16, {}}));
        for (u32 i = 0; i < 64; ++i)
            guest.Remove(kBase + i * kPage);
        const auto stats = guest.process->GetStats();
        CHECK(stats.cached == (warm ? 64 : 0));
        CHECK(stats.misses == 0);
        CHECK(stats.functions == 0);
    }
    for (u32 i = 0; i < 64; ++i) {
        const u64 pc = kBase + i * kPage;
        guest.memory.Write(pc, {Movz(0, 100 + i), Svc(0)});
        REQUIRE(guest.process->Map({pc, 8, {}}));
        guest.Run(pc, 100 + i);
    }
    CHECK(guest.process->GetStats().misses == 64);
    for (u32 i = 0; i < 64; ++i)
        guest.Remove(kBase + i * kPage);
}

TEST_CASE("NRO reload uses the full edited executable span and verifies layout before reuse", "[cpu]") {
    Directory directory;
    {
        Guest guest(directory.path);
        guest.Load(kBase, 7, false);
        guest.Remove(kBase);
        guest.Load(kBase, 42, false);
        guest.Run(kBase, 42);
        guest.Remove(kBase);
        guest.Load(kBase, 7, false, kReturn);
        guest.Remove(kBase);
    }
    const auto hash = "2bd505b555324eb67c065a2a417069effda57dc2dad2b29f20c7673b449f0b5e";
    REQUIRE(fs::is_regular_file(directory.path / "nro" / hash / "aot.cache"));
    CHECK_FALSE(fs::exists(directory.path / "aot.cache"));
    Guest guest(directory.path);
    guest.Load(kBase, 7, true);
    guest.Run(kBase, 7);
    CHECK(guest.process->GetStats().misses == 0);
    guest.memory.Write(kBase, {Movz(0, 55)});
    guest.process->Invalidate(kBase, 4);
    guest.Run(kBase, 55);
    CHECK(guest.process->GetStats().misses == 1);
    guest.Remove(kBase);
    guest.Load(kBase + kPage, 7, false);
    guest.Run(kBase + kPage, 7);
    guest.process.reset();
    guest.Run(kBase + kPage, 7);
}

TEST_CASE("An image can only publish against its original mapping", "[cpu]") {
    std::binary_semaphore building{0}, resume{0};
    Guest guest({}, [&] {
        building.release();
        static_cast<void>(resume.try_acquire_for(20s));
    });
    guest.memory.Write(kBase, {Movz(0, 7), Svc(0), kReturn});
    const std::array entries{kBase};
    REQUIRE(guest.process->Map({kBase, 12, entries}));
    REQUIRE(building.try_acquire_for(20s));
    SECTION("edited while publication was pending") {
        guest.memory.Write(kBase, {Movz(0, 42)});
        guest.process->Invalidate(kBase, 4);
        resume.release();
        REQUIRE(guest.offered.try_acquire_for(20s));
        CHECK_FALSE(guest.accepted);
        guest.Run(kBase, 42);
        CHECK(guest.process->GetStats().misses == 1);
    }
    SECTION("removed and remapped while the previous worker drains") {
        std::jthread removing([&] { guest.process->Unmap(kBase); });
        const auto deadline = std::chrono::steady_clock::now() + 10s;
        while (!guest.process->Map({kBase, 12, {}})) {
            if (std::chrono::steady_clock::now() >= deadline)
                FAIL("could not reuse the address while the previous worker drained");
            std::this_thread::yield();
        }
        resume.release();
        removing.join();
        REQUIRE(guest.offered.try_acquire_for(20s));
        CHECK_FALSE(guest.accepted);
        guest.Run(kBase, 7);
        CHECK(guest.process->GetStats().misses == 1);
    }
    SECTION("unrelated map while publication was pending") {
        guest.memory.Write(kBase + kPage, {Movz(0, 9), Svc(0)});
        REQUIRE(guest.process->Map({kBase + kPage, 8, {}}));
        resume.release();
        REQUIRE(guest.offered.try_acquire_for(20s));
        guest.Run(kBase, 7);
        CHECK(guest.process->GetStats().misses == (guest.accepted ? 0 : 1));
        guest.Run(kBase + kPage, 9);
    }
}

} // namespace
} // namespace lichii::test
