#include "cpu/testing/a64.hpp"
#include "os/svc/program.test.hpp"

namespace lichii::os::svc {
namespace {

using namespace lichii::test::a64;

TEST_CASE("A64 RELRO becomes read-only and a guest write terminates at the fault boundary") {
    constexpr std::array code{
        AddImmediate(0, 20, 0), AddImmediate(1, 19, 0), Movz(2, 1), Svc(2), Store(0, 20), Svc(7)};
    Program program{code};
    program.initial.x[19] = kSize;
    program.Run();
    auto fault = program.guest->Fault();
    REQUIRE(fault.has_value());
    CHECK(fault->kind == cpu::Exception::Kind::DataAbort);
    CHECK(fault->access == cpu::Access::Write);
    CHECK(fault->address == kData);
    CHECK(program.process->Memory().Query(kData).permission == MemoryPermission::Read);
}

} // namespace
} // namespace lichii::os::svc
