#include "cpu/testing/a64.hpp"
#include "cpu/testing/guest.hpp"
#include "os/kernel/memory/memory.hpp"
#include "os/kernel/sched/fixture.test.hpp"

namespace lichii::os::test {
namespace {

TEST_CASE("A recompiled A64 caller keeps its Host and arena across core handoff") {
    using namespace lichii::test::a64;
    constexpr u64 kCode = 0x800'0000;
    constexpr std::array code{Svc(1), SubImmediate(0, 0, 1), BranchNonzero(0, -1), Svc(2)};
    auto arena = memory::Arena::Create(32);
    REQUIRE(arena);
    REQUIRE(arena->Map(kCode, 0x10000, MemoryType::CodeData, MemoryPermission::ReadWrite).Ok());
    REQUIRE(arena->Write(kCode, code));
    const std::array images{cpu::CodeImage{kCode, 0x10000, {}}};
    auto backend = cpu::Process::Create({.model = cpu::Model::CortexA57,
                                         .isa = cpu::Isa::A64,
                                         .arena = {reinterpret_cast<std::byte*>(arena->Base()), 32},
                                         .modules = images});
    REQUIRE(backend.has_value());
    auto limits = MakeRef<ResourceLimit>();
    REQUIRE(limits->SetLimit(LimitableResource::Threads, 2));
    auto process = MakeRef<Process>(ProcessInfo{}, std::move(arena), limits);
    process->AttachCpu(std::move(*backend));
    std::atomic<bool> preempted{false}, advanced{false}, resumed{false};
    Scheduler scheduler;
    auto caller = scheduler.Create(process, {.id = 1}).value();
    auto urgent = scheduler.Create(process, {.id = 2, .priority = 43}).value();
    auto host = std::make_shared<lichii::test::ScriptedHost>();
    std::weak_ptr<cpu::Host> weak = host;
    host->svc = [&](cpu::Registers& registers, u32 number) {
        if (number == 1) {
            advanced = registers.pc == kCode + 4;
            return scheduler.Start(*urgent, [&](auto&) { preempted = true; }).Ok() ? cpu::Next::Resume
                                                                                   : cpu::Next::Exit;
        }
        resumed = number == 2 && registers.pc == kCode + sizeof(code) && preempted;
        return cpu::Next::Exit;
    };
    host->poll = [&](auto&) { return scheduler.Poll(*caller) ? cpu::Next::Resume : cpu::Next::Exit; };
    caller->BindCpu(host);
    host.reset();
    process = nullptr;
    REQUIRE_FALSE(weak.expired());
    REQUIRE(scheduler
                .Start(*caller,
                       [](auto& self) {
                           cpu::Registers registers{};
                           registers.pc = kCode;
                           registers.x[0] = 128;
                           self.Cpu().Run(registers);
                       })
                .Ok());
    REQUIRE(Until([&] { return caller->IsSignaled(); }));
    scheduler.Join();
    CHECK(advanced);
    CHECK(preempted);
    CHECK(resumed);
    CHECK_FALSE(weak.expired());
    caller = nullptr;
    CHECK(weak.expired());
}

} // namespace
} // namespace lichii::os::test
