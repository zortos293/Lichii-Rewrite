#include <algorithm>
#include <array>
#include <barrier>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <random>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "cpu/aot/builder.hpp"
#include "cpu/core/process.hpp"
#include "cpu/testing/a64.hpp"
#include "cpu/testing/guest.hpp"

namespace lichii::test {
namespace {

using namespace a64;
using namespace cpu;
constexpr u64 kBase = 0x800'0000;
constexpr u64 kFar = GuestMemory::kSize - 0x4000;
constexpr u32 kCallX1 = 0xd63f0020;

TEST_CASE("The public process factory builds on a miss and loads on the next launch", "[cpu]") {
    namespace fs = std::filesystem;
    using namespace std::chrono_literals;
    GuestMemory memory;
    memory.Commit(kBase, 0x4000);
    memory.Write(kBase, {Movz(0, 42), Svc(0), kReturn});
    const std::array entries{kBase};
    const std::array modules{CodeImage{kBase, 4096, entries}};
    const auto directory =
        fs::temp_directory_path() / ("lichii-factory-" + std::to_string(std::random_device{}()));
    REQUIRE(fs::create_directory(directory));
    const ProcessConfig config{Model::CortexA57, Isa::A64, memory.arena(), modules, directory};
    {
        auto process = Process::Create(config);
        REQUIRE(process);
        ScriptedHost host;
        Registers registers{.pc = kBase};
        (*process)->NewThread(host)->Run(registers);
        REQUIRE_FALSE(host.exception);
        CHECK(registers.x[0] == 42);
        const auto until = std::chrono::steady_clock::now() + 20s;
        while (!fs::exists(directory / "aot.cache") && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(1ms);
        REQUIRE(fs::exists(directory / "aot.cache"));
    }
    {
        auto manual = RecompiledProcess::Create(config);
        REQUIRE(manual);
        CHECK((*manual)->GetStats().cached == 0);
        REQUIRE((*manual)->CompileAhead());
    }
    {
        auto process = Process::Create(config);
        REQUIRE(process);
        CHECK((*process)->GetStats().cached == 1);
        ScriptedHost host;
        const auto thread = (*process)->NewThread(host);
        Registers registers{.pc = kBase};
        thread->Run(registers);
        REQUIRE_FALSE(host.exception);
        CHECK(registers.x[0] == 42);
        CHECK((*process)->GetStats().misses == 0);
        CHECK((*process)->GetStats().functions == 0);
        process->reset();
        registers = {.pc = kBase};
        thread->Run(registers);
        CHECK(registers.x[0] == 42);
    }
    fs::remove_all(directory);
}

TEST_CASE("A guest thread can start after stopping its process's background builder", "[cpu]") {
    GuestMemory memory;
    memory.Commit(kBase, 0x4000);
    std::array<u64, 1024> entries;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        entries[i] = kBase + i * 16;
        memory.Write(entries[i], {Movz(0, static_cast<u32>(i)), Svc(0), kReturn});
    }
    const std::array modules{CodeImage{kBase, 0x4000, entries}};
    auto process = Process::Create({Model::CortexA78C, Isa::A64, memory.arena(), modules});
    REQUIRE(process);
    ScriptedHost host;
    const auto thread = (*process)->NewThread(host);
    process->reset();
    Registers r{.pc = entries.back()};
    thread->Run(r);
    CHECK_FALSE(host.exception);
    CHECK(r.x[0] == entries.size() - 1);
}

TEST_CASE("A call spans a sparse address space and faults at the exact unmapped target", "[cpu]") {
    GuestMemory memory;
    memory.Commit(kBase, 0x4000);
    memory.Commit(kFar, 0x4000);
    memory.Write(kBase, {kCallX1, AddImmediate(0, 0, 1), Svc(0)});
    memory.Write(kFar, {Movz(0, 41), kReturn});
    const std::array starts{kBase, kFar};
    const std::array modules{CodeImage{kBase, 12, std::span(starts).first(1)},
                             CodeImage{kFar, 8, std::span(starts).last(1)}};
    for (const bool ahead : {false, true}) {
        auto process = RecompiledProcess::Create({Model::CortexA57, Isa::A64, memory.arena(), modules});
        REQUIRE(process);
        if (ahead)
            REQUIRE((*process)->CompileAhead());
        CHECK_FALSE((*process)->Map({kFar, 4, {}}));
        ScriptedHost host;
        const auto thread = (*process)->NewThread(host);
        Registers r{.x = {0, kFar}, .pc = kBase};
        thread->Run(r);
        REQUIRE_FALSE(host.exception);
        CHECK(r.x[0] == 42);
        const auto cold = (*process)->GetStats().misses;
        CHECK(cold == (ahead ? 0 : 2));
        r.pc = kBase;
        thread->Run(r);
        CHECK((*process)->GetStats().misses == cold);
        constexpr u64 kHole = kFar - 0x8000;
        r = {.x = {0, kHole}, .pc = kBase};
        thread->Run(r);
        REQUIRE(host.exception);
        CHECK(host.exception->kind == Exception::Kind::InstructionAbort);
        CHECK(host.exception->address == kHole);
        CHECK(r.pc == kHole);
        CHECK(r.x[kLink] == kBase + 4);
        process->reset();
        host.exception.reset();
        r = {.x = {0, kFar}, .pc = kBase};
        thread->Run(r);
        CHECK_FALSE(host.exception);
        CHECK(r.x[0] == 42);
    }
}

TEST_CASE("Repeated tail jumps between dispatch pages do not grow the host stack", "[cpu]") {
    GuestMemory memory;
    memory.Commit(kBase, 0x4000);
    memory.Commit(kFar, 0x4000);
    memory.Write(kBase, {SubImmediate(0, 0, 1), BranchNonzero(0, 2), Svc(0), BranchRegister(1)});
    memory.Write(kFar, {BranchRegister(2)});
    const std::array modules{CodeImage{kBase, 16, {}}, CodeImage{kFar, 4, {}}};
    auto process = RecompiledProcess::Create({Model::CortexA57, Isa::A64, memory.arena(), modules});
    REQUIRE(process);
    ScriptedHost host;
    Registers r{.x = {200'000, kFar, kBase}, .pc = kBase};
    (*process)->NewThread(host)->Run(r);
    CHECK_FALSE(host.exception);
    CHECK(r.x[0] == 0);
    CHECK(r.pc == kBase + 12);
    CHECK((*process)->GetStats().misses == 2);
}

TEST_CASE("All 64 dynamic image slots can be unmapped and reused", "[cpu]") {
    GuestMemory memory;
    memory.Commit(kBase, 65 * 4096);
    auto process = RecompiledProcess::Create({Model::CortexA57, Isa::A64, memory.arena(), {}});
    REQUIRE(process);
    ScriptedHost host;
    const auto thread = (*process)->NewThread(host);
    for (u32 round : {1U, 2U}) {
        for (u32 i = 0; i < 64; ++i) {
            const u64 pc = kBase + i * 4096;
            memory.Write(pc, {Movz(0, round * 100 + i), Svc(0)});
            REQUIRE((*process)->Map({pc, 8, {}}));
            Registers r{.pc = pc};
            thread->Run(r);
            REQUIRE_FALSE(host.exception);
            REQUIRE(r.x[0] == round * 100 + i);
        }
        CHECK_FALSE((*process)->Map({kBase + 64 * 4096, 8, {}}));
        for (u32 i = 0; i < 64; ++i)
            (*process)->Unmap(kBase + i * 4096);
    }
}

class PendingModule {
public:
    PendingModule(RecompiledProcess& process, const ProcessConfig& config)
        : process_(process), generation_(process.Generation()) {
        auto worker = aot::Start(config, generation_, [&](u64, LxSnxModule* module) {
            module_.reset(module);
            return true;
        });
        REQUIRE(worker.joinable());
        worker.join();
        REQUIRE(module_);
    }

    bool Publish() {
        if (!process_.Publish(generation_, module_.get()))
            return false;
        module_.release();
        return true;
    }

private:
    RecompiledProcess& process_;
    u64 generation_;
    std::unique_ptr<LxSnxModule, decltype(&lx_snx_module_free)> module_{nullptr, lx_snx_module_free};
};

TEST_CASE("A mapped image can publish across unrelated changes but not an edit or a remap", "[cpu]") {
    GuestMemory memory;
    memory.Commit(kBase, 0x4000);
    memory.Commit(kFar, 0x4000);
    memory.Write(kBase, {Movz(0, 42), Svc(0), kReturn});
    const std::array entries{kBase};
    const std::array modules{CodeImage{kBase, 12, entries}};
    auto created = RecompiledProcess::Create({Model::CortexA57, Isa::A64, memory.arena(), {}});
    REQUIRE(created);
    auto& process = **created;
    REQUIRE(process.Map(modules.front()));
    REQUIRE(process.Map({kFar, 12, {}}));
    PendingModule pending(process, {Model::CortexA57, Isa::A64, memory.arena(), modules});
    SECTION("unrelated map") {
        REQUIRE(process.Map({kFar + 4096, 12, {}}));
    }
    SECTION("unrelated invalidation") {
        process.Invalidate(kFar, 4);
    }
    SECTION("unrelated unmap") {
        process.Unmap(kFar);
    }
    SECTION("edit crossing the image boundary") {
        process.Invalidate(kBase - 4, 5);
        REQUIRE_FALSE(pending.Publish());
        return;
    }
    SECTION("remap at the same address") {
        process.Unmap(kBase);
        REQUIRE_FALSE(pending.Publish());
        REQUIRE(process.Map(modules.front()));
        REQUIRE_FALSE(pending.Publish());
        return;
    }
    REQUIRE(pending.Publish());
    ScriptedHost host;
    Registers registers{.pc = kBase};
    process.NewThread(host)->Run(registers);
    CHECK_FALSE(host.exception);
    CHECK(registers.x[0] == 42);
    CHECK(process.GetStats().misses == 0);
}

TEST_CASE("The public process reuses a dynamic image at the same address", "[cpu]") {
    namespace fs = std::filesystem;
    using namespace std::chrono_literals;
    GuestMemory memory;
    memory.Commit(kBase, 0x4000);
    memory.Write(kBase, {Movz(0, 42), Svc(0), kReturn});
    const std::array entries{kBase};
    const auto directory =
        fs::temp_directory_path() / ("lichii-remap-" + std::to_string(std::random_device{}()));
    REQUIRE(fs::create_directory(directory));
    auto process = Process::Create({Model::CortexA57, Isa::A64, memory.arena(), {}, directory});
    REQUIRE(process);
    const CodeImage image{kBase, 12, entries};
    REQUIRE((*process)->Map(image));
    const auto cached = [&] {
        const auto nro = directory / "nro";
        return fs::exists(nro) && std::ranges::any_of(fs::directory_iterator(nro), [](const auto& entry) {
                   return fs::exists(entry.path() / "aot.cache");
               });
    };
    const auto until = std::chrono::steady_clock::now() + 20s;
    while (!cached() && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(1ms);
    REQUIRE(cached());
    (*process)->Unmap(kBase);
    ScriptedHost host;
    auto thread = (*process)->NewThread(host);
    for (u32 i = 1; i <= 64; ++i) {
        REQUIRE((*process)->Map(image));
        REQUIRE((*process)->GetStats().cached == i);
        Registers registers{.pc = kBase};
        thread->Run(registers);
        REQUIRE_FALSE(host.exception);
        REQUIRE(registers.x[0] == 42);
        (*process)->Unmap(kBase);
    }
    CHECK((*process)->GetStats().misses == 0);
    CHECK((*process)->GetStats().functions == 0);
    process->reset();
    Registers registers{.pc = kBase};
    thread->Run(registers);
    REQUIRE(host.exception);
    CHECK(host.exception->kind == Exception::Kind::InstructionAbort);
    thread.reset();
    fs::remove_all(directory);
}

TEST_CASE("A suspended caller cannot reuse the previous page after a remap", "[cpu]") {
    GuestMemory memory;
    memory.Commit(kBase, 0x4000);
    memory.Commit(kFar, 0x4000);
    memory.Write(kBase, {kCallX1, Svc(1), kCallX1, Svc(0)});
    memory.Write(kFar, {Movz(0, 7), kReturn});
    const std::array modules{CodeImage{kBase, 16, {}}};
    auto process = RecompiledProcess::Create({Model::CortexA57, Isa::A64, memory.arena(), modules});
    REQUIRE(process);
    const std::array entries{kFar};
    const std::array dynamic{CodeImage{kFar, 8, entries}};
    REQUIRE((*process)->Map(dynamic.front()));
    PendingModule pending(**process, {Model::CortexA57, Isa::A64, memory.arena(), dynamic});
    REQUIRE(pending.Publish());
    std::barrier ready(2);
    ScriptedHost host;
    u64 first{};
    host.svc = [&](Registers& state, u32 number) {
        if (!number)
            return Next::Exit;
        first = state.x[0];
        ready.arrive_and_wait();
        ready.arrive_and_wait();
        return Next::Resume;
    };
    Registers registers{.x = {0, kFar}, .pc = kBase};
    std::jthread caller([&] { (*process)->NewThread(host)->Run(registers); });
    ready.arrive_and_wait();
    (*process)->Unmap(kFar);
    memory.Write(kFar, {Movz(0, 42), kReturn});
    const auto remapped = (*process)->Map({kFar, 8, {}});
    ready.arrive_and_wait();
    caller.join();
    REQUIRE(remapped);
    REQUIRE_FALSE(host.exception);
    CHECK(first == 7);
    CHECK(registers.x[0] == 42);
}

TEST_CASE("A startup group checks all its images but not dynamic code in a gap", "[cpu]") {
    GuestMemory memory;
    memory.Commit(kBase, 0x4000);
    memory.Write(kBase, {Movz(0, 7), Svc(0), kReturn});
    memory.Write(kBase + 8192, {Movz(0, 42), Svc(0), kReturn});
    const std::array first{kBase}, last{kBase + 8192};
    const std::array modules{CodeImage{kBase, 12, first}, CodeImage{kBase + 8192, 12, last}};
    const ProcessConfig config{Model::CortexA57, Isa::A64, memory.arena(), modules};
    auto process = RecompiledProcess::Create(config);
    REQUIRE(process);
    PendingModule pending(**process, config);
    REQUIRE((*process)->Map({kBase + 4096, 12, {}}));
    SECTION("a later startup image was invalidated") {
        (*process)->Invalidate(kBase + 8192, 4);
        CHECK_FALSE(pending.Publish());
    }
    SECTION("only the gap changed") {
        (*process)->Invalidate(kBase + 4096, 4);
        CHECK(pending.Publish());
    }
}

TEST_CASE("Dispatch does not revive invalidated JIT or late AOT code", "[cpu]") {
    GuestMemory memory;
    memory.Commit(kBase, 0x4000);
    memory.Write(kBase, {Movz(0, 1), AddImmediate(0, 0, 1), Svc(0)});
    const std::array entries{kBase};
    const std::array modules{CodeImage{kBase, 12, entries}};
    auto process = RecompiledProcess::Create({Model::CortexA57, Isa::A64, memory.arena(), modules});
    REQUIRE(process);
    const u64 generation = (*process)->Generation();
    const std::array<u64, 1> offsets{0};
    const LxSnxImage image{kBase, 12, offsets.data(), offsets.size()};
    const LxSnxConfig config{
        LX_SNX_ABI, reinterpret_cast<u8*>(memory.Host(0)), GuestMemory::kSize - 1, 0, &image, 1, nullptr};
    std::array<char, 128> error{};
    std::unique_ptr<LxSnxCode, decltype(&lx_snx_code_free)> code(
        lx_snx_code_new(&config, error.data(), error.size()), lx_snx_code_free);
    REQUIRE(code);
    auto* stale = lx_snx_compile_ahead(code.get(), 0, error.data(), error.size());
    REQUIRE(stale);
    ScriptedHost host;
    const auto thread = (*process)->NewThread(host);
    Registers r{.pc = kBase};
    thread->Run(r);
    REQUIRE(r.x[0] == 2);
    memory.Write(kBase + 4, {AddImmediate(0, 0, 41)});
    (*process)->Invalidate(kBase + 5, 1);
    REQUIRE_FALSE((*process)->Publish(generation, stale));
    lx_snx_module_free(stale);
    auto* fresh = lx_snx_compile_ahead(code.get(), 0, error.data(), error.size());
    REQUIRE(fresh);
    REQUIRE((*process)->Publish((*process)->Generation(), fresh));
    r.pc = kBase;
    thread->Run(r);
    CHECK(r.x[0] == 42);
    CHECK((*process)->GetStats().misses == 1);
    memory.Write(kBase + 4, {AddImmediate(0, 0, 99)});
    (*process)->Invalidate(kBase + 4, 4);
    r.pc = kBase;
    thread->Run(r);
    CHECK(r.x[0] == 100);
    CHECK((*process)->GetStats().misses == 2);
    CHECK_FALSE(host.exception);
}

TEST_CASE("A JIT budget rollover preserves mapped images and suspended guest frames", "[cpu]") {
    GuestMemory memory;
    memory.Commit(kBase, 0x4000);
    memory.Commit(kFar, 0x4000);
    memory.Write(kBase, {Svc(1), kCallX1, AddImmediate(0, 0, 1), Svc(0)});
    memory.Write(kFar, {Movz(0, 41), kReturn});
    const std::array modules{CodeImage{kBase, 16, {}}};
    auto process = RecompiledProcess::Create({Model::CortexA57, Isa::A64, memory.arena(), modules}, 1);
    REQUIRE(process);
    REQUIRE((*process)->Map({kFar, 8, {}}));
    std::barrier ready(2);
    ScriptedHost worker;
    worker.svc = [&](Registers&, u32 number) {
        if (!number)
            return Next::Exit;
        ready.arrive_and_wait();
        ready.arrive_and_wait();
        return Next::Resume;
    };
    Registers r{.x = {0, kFar}, .pc = kBase};
    std::jthread suspended([&] { (*process)->NewThread(worker)->Run(r); });
    ready.arrive_and_wait();
    ScriptedHost host;
    Registers other{.pc = kFar};
    other.x[kLink] = kBase + 12;
    (*process)->NewThread(host)->Run(other);
    ready.arrive_and_wait();
    suspended.join();
    REQUIRE_FALSE(worker.exception);
    REQUIRE_FALSE(host.exception);
    CHECK(r.x[0] == 42);
    CHECK(other.x[0] == 41);
    CHECK((*process)->GetStats().functions >= 3);
    (*process)->Unmap(kFar);
}

void Stress(std::chrono::milliseconds duration) {
    GuestMemory memory;
    memory.Commit(kBase, 0x4000);
    memory.Commit(kFar, 0x4000);
    memory.Write(kBase, {kCallX1, AddImmediate(0, 0, 1), Svc(0)});
    memory.Write(kFar, {Movz(0, 41), kReturn});
    const std::array modules{CodeImage{kBase, 12, {}}, CodeImage{kFar, 8, {}}};
    auto process =
        RecompiledProcess::Create({Model::CortexA57, Isa::A64, memory.arena(), modules}, 4 * 1024 * 1024);
    REQUIRE(process);
    constexpr std::size_t kThreads = 8;
    std::array<ScriptedHost, kThreads> hosts;
    std::array<std::unique_ptr<Thread>, kThreads> threads;
    std::array<u64, kThreads> calls{};
    std::array<u64, kThreads> failures{};
    std::barrier ready(kThreads);
    std::vector<std::jthread> workers;
    for (std::size_t i = 0; i < kThreads; ++i)
        threads[i] = (*process)->NewThread(hosts[i]);
    for (std::size_t i = 0; i < kThreads; ++i) {
        workers.emplace_back([&, i] {
            threads[(i + 1) % kThreads]->RequestPoll();
            ready.arrive_and_wait();
            const auto end = std::chrono::steady_clock::now() + duration;
            do {
                threads[(i + 1) % kThreads]->RequestPoll();
                Registers r{.x = {0, kFar}, .pc = kBase};
                threads[i]->Run(r);
                if (hosts[i].exception || r.x[0] != 42 || r.pc != kBase + 12)
                    ++failures[i];
                if (++calls[i] % 64 == 0)
                    (*process)->Invalidate(i % 2 ? kBase + 4 : kFar, 4);
            } while (calls[i] < 128 || std::chrono::steady_clock::now() < end);
        });
    }
    workers.clear();
    u64 total = 0;
    u64 polls = 0;
    for (std::size_t i = 0; i < kThreads; ++i) {
        CAPTURE(i);
        CHECK(failures[i] == 0);
        CHECK(calls[i] >= 128);
        CHECK(hosts[i].polls > 0);
        total += calls[i];
        polls += hosts[i].polls;
    }
    const auto stats = (*process)->GetStats();
    CHECK(stats.functions > 2);
    std::cout << total << " calls, " << polls << " polls, " << (*process)->Generation() << " invalidations, "
              << stats.functions << " JIT functions\n";
}

TEST_CASE("Concurrent dispatch, polls and invalidations", "[cpu]") {
    Stress(std::chrono::milliseconds::zero());
}

TEST_CASE("Eight concurrent guest threads for sixty seconds", "[.stress]") {
    Stress(std::chrono::seconds(60));
}

} // namespace
} // namespace lichii::test
