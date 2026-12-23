#include <array>
#include <thread>
#include <vector>

#include <catch2/catch_template_test_macros.hpp>
#include <catch2/catch_test_macros.hpp>

#include "cpu/cpu.hpp"
#include "cpu/testing/a64.hpp"
#include "cpu/testing/fake.hpp"
#include "cpu/testing/guest.hpp"

// The rules in cpu.hpp, for each backend.
namespace lichii::test {
namespace {

using namespace a64;
using cpu::Exception;
using cpu::Next;
using cpu::Registers;

constexpr u64 kCode = 0x800'0000;
constexpr u64 kCodeSize = 0x4000;
constexpr u64 kData = 0x1000'0000;
constexpr u64 kPlugin = 0x2000'0000;

struct Recompiled {
    static std::unique_ptr<cpu::Process> Create(const cpu::ProcessConfig& config) {
        auto process = cpu::Process::Create(config);
        INFO((process ? "" : process.error()));
        REQUIRE(process);
        return std::move(*process);
    }
};

struct Fake {
    static std::unique_ptr<cpu::Process> Create(const cpu::ProcessConfig& config) {
        return CreateFakeProcess(config);
    }
};

template <typename Backend>
struct Machine {
    GuestMemory memory;
    std::unique_ptr<cpu::Process> process;
    ScriptedHost host;

    explicit Machine(std::initializer_list<u32> program, cpu::Model model = cpu::Model::CortexA57) {
        memory.Commit(kCode, kCodeSize);
        memory.Commit(kData, 0x1000);
        memory.Commit(kPlugin, 0x1000);
        memory.Write(kCode, program);
        const std::array modules{cpu::CodeImage{.address = kCode, .size = kCodeSize, .entries = {}}};
        process = Backend::Create(
            {.model = model, .isa = cpu::Isa::A64, .arena = memory.arena(), .modules = modules});
    }

    Registers Run(Registers registers = {}) {
        if (registers.pc == 0)
            registers.pc = kCode;
        process->NewThread(host)->Run(registers);
        return registers;
    }
};

} // namespace

TEMPLATE_TEST_CASE("An SVC sees and changes the guest's registers", "[cpu]", Recompiled, Fake) {
    Machine<TestType> machine(
        {Movz(0, 7), Svc(0x21), AddImmediate(2, 1, 1), BranchEqual(2), Movz(2, 0), Svc(0x7F)});
    machine.host.svc = [&](Registers& registers, u32 number) {
        if (number == 0x7F)
            return Next::Exit;
        CHECK(number == 0x21);
        CHECK(registers.pc == kCode + 8);
        CHECK(registers.x[0] == 7);
        CHECK(registers.sp == 0x1234560);
        CHECK(registers.v[31].high == 99);
        registers.x[1] = 41;
        registers.zero = 1;
        return Next::Resume;
    };
    Registers start{.sp = 0x1234560};
    start.v[31].high = 99;
    const Registers end = machine.Run(start);
    CHECK(end.x[2] == 42);
    CHECK(end.pc == kCode + 24);
    CHECK(end.v[31].high == 99);
}

TEMPLATE_TEST_CASE("The guest goes on where the host puts pc", "[cpu]", Recompiled, Fake) {
    Machine<TestType> machine({Svc(1), Svc(2), Movz(0, 5), Svc(3)});
    machine.host.svc = [](Registers& registers, u32 number) {
        CHECK(number != 2);
        registers.pc += number == 1 ? 4 : 0;
        return number == 3 ? Next::Exit : Next::Resume;
    };
    CHECK(machine.Run().x[0] == 5);
}

TEMPLATE_TEST_CASE("Exit leaves nested guest calls", "[cpu]", Recompiled, Fake) {
    Machine<TestType> machine({BranchLink(2), Brk(0), BranchLink(2), Brk(0), Svc(0)});
    CHECK(machine.Run().pc == kCode + 20);
    CHECK_FALSE(machine.host.exception);
    CHECK(machine.Run().pc == kCode + 20);
}

TEMPLATE_TEST_CASE("Exceptions stop at the instruction, and the host can step over it", "[cpu]", Recompiled,
                   Fake) {
    Machine<TestType> machine({Movz(0, 1), kUndefined, Movz(1, 2), Brk(0x55), Movz(2, 3), Svc(0)});
    std::vector<Exception> raised;
    machine.host.raise = [&](Registers& registers, const Exception& exception) {
        CHECK(registers.pc == exception.address);
        raised.push_back(exception);
        registers.pc += 4;
        return Next::Resume;
    };
    const Registers end = machine.Run();
    CHECK(end.x[0] == 1);
    CHECK(end.x[1] == 2);
    CHECK(end.x[2] == 3);
    REQUIRE(raised.size() == 2);
    CHECK(raised[0].kind == Exception::Kind::UndefinedInstruction);
    CHECK(raised[0].address == kCode + 4);
    CHECK(raised[0].detail == kUndefined);
    CHECK(raised[1].kind == Exception::Kind::Breakpoint);
    CHECK(raised[1].address == kCode + 12);
    CHECK(raised[1].detail == 0x55);
}

TEMPLATE_TEST_CASE("A jump to no code is an instruction abort", "[cpu]", Recompiled, Fake) {
    Machine<TestType> machine({BranchRegister(3)});
    for (const u64 target :
         {u64{0}, kData, kCode + kCodeSize, kCode + 2, (u64{1} << GuestMemory::kAddressBits) + kCode}) {
        Registers start;
        start.x[3] = target;
        CHECK(machine.Run(start).pc == target);
        REQUIRE(machine.host.exception);
        CHECK(machine.host.exception->kind == Exception::Kind::InstructionAbort);
        CHECK(machine.host.exception->address == target);
    }
}

TEMPLATE_TEST_CASE("RequestPoll reaches a guest that spins", "[cpu]", Recompiled, Fake) {
    Machine<TestType> machine({Svc(0), AddImmediate(0, 0, 1), Branch(-1)});
    std::atomic<bool> spinning = false;
    machine.host.svc = [&](Registers&, u32) {
        spinning = true;
        spinning.notify_all();
        return Next::Resume;
    };
    machine.host.poll = [](Registers& registers) {
        registers.x[1] = registers.x[0];
        return Next::Exit;
    };
    const auto thread = machine.process->NewThread(machine.host);
    std::jthread other([&] {
        spinning.wait(false);
        thread->RequestPoll();
    });
    Registers registers{.pc = kCode};
    thread->Run(registers);
    CHECK(registers.x[1] == registers.x[0]);
    CHECK(machine.host.polls == 1);
}

TEMPLATE_TEST_CASE("Requests merge, and one from before Run or during an SVC counts", "[cpu]", Recompiled,
                   Fake) {
    Machine<TestType> machine({Movz(0, 3), Svc(1), SubImmediate(0, 0, 1), BranchNonzero(0, -1), Svc(0)});
    const auto thread = machine.process->NewThread(machine.host);
    machine.host.svc = [&](Registers&, u32 number) {
        if (number == 1)
            thread->RequestPoll();
        return number == 0 ? Next::Exit : Next::Resume;
    };
    std::vector<u64> polled_at;
    machine.host.poll = [&](Registers& registers) {
        polled_at.push_back(registers.pc);
        return Next::Resume;
    };
    Registers registers{.pc = kCode + 8};
    registers.x[0] = 3;
    thread->RequestPoll();
    thread->RequestPoll();
    thread->Run(registers);
    CHECK(polled_at.size() == 1);
    registers.pc = kCode;
    thread->Run(registers);
    REQUIRE(polled_at.size() == 2);
    CHECK(polled_at[1] == kCode + 8);
    CHECK(registers.x[0] == 0);
}

TEMPLATE_TEST_CASE("Invalidate replaces code that already ran", "[cpu]", Recompiled, Fake) {
    Machine<TestType> machine({BranchLink(3), AddImmediate(0, 0, 1), Svc(0), Movz(1, 0), Movz(0, 1),
                               AddImmediate(30, 30, 0), kReturn});
    // The change is in the middle of a function that another one calls directly.
    CHECK(machine.Run({.pc = kCode}).x[0] == 2);
    machine.memory.Write(kCode + 16, {Movz(0, 41)});
    machine.process->Invalidate(kCode + 16, 4);
    CHECK(machine.Run({.pc = kCode}).x[0] == 42);
}

TEMPLATE_TEST_CASE("A host call may change the code that runs next", "[cpu]", Recompiled, Fake) {
    Machine<TestType> machine(
        {Movz(5, 0), BranchLink(5), Svc(1), BranchLink(3), Svc(0), kUndefined, Movz(0, 1), kReturn});
    machine.host.svc = [&](Registers& registers, u32 number) {
        if (number == 0)
            return Next::Exit;
        CHECK(registers.x[0] == 1);
        machine.memory.Write(kCode + 24, {Movz(0, 2)});
        machine.process->Invalidate(kCode + 24, 4);
        return Next::Resume;
    };
    CHECK(machine.Run().x[0] == 2);
}

TEMPLATE_TEST_CASE("A patch to the instruction following an SVC is visible on resume", "[cpu]", Recompiled,
                   Fake) {
    Machine<TestType> machine({Svc(1), Movz(1, 1), Svc(0)});
    machine.host.svc = [&](Registers& registers, u32 number) {
        if (!number)
            return Next::Exit;
        machine.memory.Write(registers.pc, {Movz(1, 42)});
        machine.process->Invalidate(registers.pc, 4);
        return Next::Resume;
    };
    CHECK(machine.Run().x[1] == 42);
}

TEMPLATE_TEST_CASE("IC IVAU by the guest needs no Invalidate", "[cpu]", Recompiled, Fake) {
    Machine<TestType> machine({BranchLink(16), Store(1, 2), InvalidateLine(2), BranchLink(13), Svc(0)});
    machine.memory.Write(kCode + 64, {Movz(0, 1), kReturn});
    Registers start;
    start.x[1] = u64{kReturn} << 32 | Movz(0, 42);
    start.x[2] = kCode + 64;
    CHECK(machine.Run(start).x[0] == 42);
}

TEMPLATE_TEST_CASE("Two threads share memory, and keep their own registers", "[cpu]", Recompiled, Fake) {
    // x3 = data, x4 = count: an atomic increment, then the thread pointer.
    Machine<TestType> machine({LoadExclusive(0, 3), AddImmediate(0, 0, 1), StoreExclusive(1, 0, 3),
                               BranchNonzero(1, -3), SubImmediate(4, 4, 1), BranchNonzero(4, -5),
                               ReadThreadPointer(5), Svc(0)});
    constexpr u64 kCount = 100'000;
    std::array<Registers, 2> registers;
    std::array<ScriptedHost, 2> hosts;
    {
        std::vector<std::jthread> threads;
        for (std::size_t i = 0; i < registers.size(); ++i) {
            registers[i].pc = kCode;
            registers[i].x[3] = kData;
            registers[i].x[4] = kCount;
            registers[i].tpidrro = 0x100 + i;
            threads.emplace_back([&, i] { machine.process->NewThread(hosts[i])->Run(registers[i]); });
        }
    }
    CHECK(machine.memory.Read(kData) == 2 * kCount);
    CHECK(registers[0].x[5] == 0x100);
    CHECK(registers[1].x[5] == 0x101);
}

TEMPLATE_TEST_CASE("A host call clears the exclusive monitor", "[cpu]", Recompiled, Fake) {
    Machine<TestType> machine({LoadExclusive(0, 3), Svc(1), StoreExclusive(1, 4, 3), LoadExclusive(0, 3),
                               StoreExclusive(2, 4, 3), Svc(0)});
    machine.host.svc = [](Registers&, u32 number) { return number == 0 ? Next::Exit : Next::Resume; };
    Registers start;
    start.x[3] = kData;
    start.x[4] = 6;
    const Registers end = machine.Run(start);
    CHECK(end.x[1] == 1);
    CHECK(end.x[2] == 0);
    CHECK(machine.memory.Read(kData) == 6);
}

TEMPLATE_TEST_CASE("The counter is the host's, at the model's rate", "[cpu]", Recompiled, Fake) {
    for (const cpu::Model model : {cpu::Model::CortexA57, cpu::Model::CortexA78C}) {
        Machine<TestType> machine({ReadCounter(0), ReadFrequency(1), Svc(0)}, model);
        machine.host.ticks = [] { return u64{123'456'789'012}; };
        const Registers end = machine.Run();
        CHECK(end.x[0] == 123'456'789'012);
        CHECK(end.x[1] == cpu::TickFrequency(model));
    }
}

TEMPLATE_TEST_CASE("Addresses wrap at the size of the arena", "[cpu]", Recompiled, Fake) {
    Machine<TestType> machine({Store(0, 3), Load(1, 4), Svc(0)});
    Registers start;
    start.x[0] = 77;
    start.x[3] = GuestMemory::kSize + kData;
    start.x[4] = 0xFFFF'FF80'0000'0000 | kData;
    CHECK(machine.Run(start).x[1] == 77);
    CHECK(machine.memory.Read(kData) == 77);
}

TEMPLATE_TEST_CASE("Images come and go at one address", "[cpu]", Recompiled, Fake) {
    Machine<TestType> machine({Movz(0, 0), BranchRegister(3)});
    Registers start;
    start.x[3] = kPlugin;
    for (const u32 value : {1U, 2U}) {
        machine.memory.Write(kPlugin, {Movz(0, value), Svc(0)});
        REQUIRE(machine.process->Map({.address = kPlugin, .size = 0x1000, .entries = {}}));
        CHECK_FALSE(machine.process->Map({.address = kPlugin, .size = 0x1000, .entries = {}}));
        machine.host.exception.reset();
        CHECK(machine.Run(start).x[0] == value);
        CHECK_FALSE(machine.host.exception);
        machine.process->Unmap(kPlugin);
        machine.Run(start);
        REQUIRE(machine.host.exception);
        CHECK(machine.host.exception->kind == Exception::Kind::InstructionAbort);
    }
}

TEMPLATE_TEST_CASE("A thread may outlive its process", "[cpu]", Recompiled, Fake) {
    Machine<TestType> machine({Movz(0, 9), Svc(0)});
    const auto thread = machine.process->NewThread(machine.host);
    machine.process.reset();
    Registers registers{.pc = kCode};
    thread->Run(registers);
    CHECK(registers.x[0] == 9);
}

} // namespace lichii::test
