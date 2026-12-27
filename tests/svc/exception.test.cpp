#include "cpu/testing/a64.hpp"
#include "os/svc/program.test.hpp"

namespace lichii::os::svc {
namespace {

using namespace lichii::test::a64;

TEST_CASE("A64 delivers the faulting context and resumes only at the guest's requested PC") {
    constexpr u32 kReadFlags = 0xd53b4204;
    constexpr std::array code{BranchNonzero(0, 15),
                              Movz(1, 20),
                              AddImmediate(2, 23, 0),
                              Svc(0x29),
                              Store(1, 20, 32),
                              kUndefined,
                              Brk(1),
                              Store(0, 20, 24),
                              Store(8, 20, 40),
                              Store(30, 20, 48),
                              AddImmediate(4, 31, 0),
                              Store(4, 20, 56),
                              kReadFlags,
                              Store(4, 20, 64),
                              Svc(7),
                              Store(0, 20),
                              Store(1, 20, 8),
                              AddImmediate(2, 31, 0),
                              Store(2, 20, 16),
                              Movz(2, 42),
                              Store(2, 1),
                              Store(21, 1, 0x58),
                              Movz(8, 0),
                              Movz(30, 0),
                              Movz(0, 0),
                              Svc(0x28),
                              Brk(2)};
    Program program{code};
    program.initial.x[8] = 99;
    program.initial.x[21] = kCode + 7 * 4;
    program.initial.x[23] = kCurrentProcess.value;
    program.initial.x[30] = 123;
    program.initial.negative = 1;
    program.initial.carry = 1;
    program.Run();
    REQUIRE_FALSE(program.guest->Fault());
    REQUIRE(program.Read(0) == 0x104);
    const auto context = program.Read(8);
    CHECK(context == program.Read(32) + 0x148);
    CHECK(program.Read(16) == context - 8);
    CHECK(program.Read(24) == 42);
    CHECK(program.Read(40) == 99);
    CHECK(program.Read(48) == 123);
    CHECK(program.Read(56) == program.initial.sp);
    CHECK(program.Read(64) == 0xa0000000);
    const auto& memory = program.process->Memory();
    CHECK(memory.Read<u64>(context + 0x40) == 99);
    CHECK(memory.Read<u64>(context + 0x48) == 123);
    CHECK(memory.Read<u64>(context + 0x50) == program.initial.sp);
    CHECK(memory.Read<u32>(context + 0x60) == 0xa0000000);
    CHECK(memory.Read<u32>(context + 0x6c) == 0x02000000);
    CHECK(memory.Read<u64>(context + 0x70) == kCode + 5 * 4);
}

TEST_CASE("A64 declining an exception leaves the original trap visible") {
    constexpr std::array code{BranchNonzero(0, 3), kUndefined,      Brk(1),    Load(2, 1, 0x58),
                              Store(2, 20),        Movz(0, 0xf801), Svc(0x28), Svc(7)};
    Program program{code};
    program.Run();
    REQUIRE(program.Read(0) == kCode + 4);
    const auto fault = program.guest->Fault();
    REQUIRE(fault);
    CHECK(fault->kind == cpu::Exception::Kind::UndefinedInstruction);
    CHECK(fault->address == kCode + 4);
    CHECK(fault->detail == kUndefined);
}

TEST_CASE("An unchanged exception PC faults again and a nested fault terminates the process") {
    constexpr std::array code{BranchNonzero(0, 3), kUndefined, Brk(1),    Load(2, 20), BranchNonzero(2, 4),
                              Store(1, 20),        Movz(0, 0), Svc(0x28), kUndefined};
    Program program{code};
    program.Run();
    REQUIRE(program.Read(0) != 0);
    const auto fault = program.guest->Fault();
    REQUIRE(fault);
    CHECK(fault->kind == cpu::Exception::Kind::UndefinedInstruction);
    CHECK(fault->address == kCode + 32);
}

TEST_CASE("The process exception frame is exclusive even when a higher priority worker faults") {
    constexpr std::array code{BranchNonzero(0, 10),
                              AddImmediate(1, 19, 0),
                              AddImmediate(2, 20, 16),
                              AddImmediate(3, 20, 0x800),
                              Movz(4, 35),
                              Movz(5, 0),
                              Svc(8),
                              AddImmediate(22, 1, 0),
                              kUndefined,
                              Svc(10),
                              BranchNonzero(22, 2),
                              Branch(3),
                              AddImmediate(0, 22, 0),
                              Svc(9),
                              Load(24, 1, 0x58),
                              Store(24, 20),
                              AddImmediate(24, 24, 4),
                              Store(24, 1, 0x58),
                              Movz(0, 0),
                              Svc(0x28),
                              Brk(2),
                              AddImmediate(20, 0, 0),
                              kUndefined,
                              Svc(10)};
    Program program{code};
    program.initial.x[19] = kCode + 21 * 4;
    program.Run();
    REQUIRE_FALSE(program.guest->Fault());
    REQUIRE(program.guest->HostError().empty());
    CHECK(program.Read(0) == kCode + 8 * 4);
    CHECK(program.Read(16) == kCode + 22 * 4);
}

TEST_CASE("ReturnFromException without a pending frame cannot return success") {
    constexpr std::array code{Svc(0x28), Store(20, 20), Svc(7)};
    Program program{code};
    program.Run();
    CHECK_FALSE(program.guest->HostError().empty());
    CHECK(program.Read(0) == 0);
}

TEST_CASE("Exiting during exception entry does not count as handling the trap") {
    for (const auto exit : {Svc(7), Svc(10)}) {
        const std::array code{BranchNonzero(0, 2), kUndefined, exit};
        Program program{code};
        program.Run();
        const auto fault = program.guest->Fault();
        REQUIRE(fault);
        CHECK(fault->address == kCode + 4);
    }
}

} // namespace
} // namespace lichii::os::svc
