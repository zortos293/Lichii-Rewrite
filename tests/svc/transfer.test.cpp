#include "cpu/testing/a64.hpp"
#include "os/svc/program.test.hpp"

namespace lichii::os::svc {
namespace {

using namespace lichii::test::a64;

TEST_CASE("A64 cannot read lent pages and fault teardown restores them without a guest close") {
    constexpr std::array code{AddImmediate(1, 19, 0),
                              Svc(1),
                              Store(1, 20),
                              AddImmediate(2, 21, 0),
                              Movz(3, 0),
                              Svc(0x15),
                              Store(0, 20, 8),
                              Load(2, 20),
                              Load(3, 2),
                              Svc(7)};
    Program program{code};
    program.initial.x[19] = 4 << 20;
    program.initial.x[21] = 0x234000;
    program.Run();
    REQUIRE(program.Read(8) == 0);
    const auto fault = program.guest->Fault();
    REQUIRE(fault);
    CHECK(fault->kind == cpu::Exception::Kind::DataAbort);
    CHECK(fault->access == cpu::Access::Read);
    const auto heap = program.Read(0);
    CHECK(fault->address == heap);
    CHECK(program.process->Limits().Current(LimitableResource::TransferMemories) == 0);
    CHECK(program.process->Memory().Query(heap).size == 4 << 20);
    CHECK(program.process->Memory().Write(heap, 42u));
}

} // namespace
} // namespace lichii::os::svc
