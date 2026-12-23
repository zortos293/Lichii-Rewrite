#include <array>
#include <cstring>

#include <catch2/catch_test_macros.hpp>

#include "cpu/core/process.hpp"
#include "cpu/fault/fault.hpp"
#include "cpu/fault/page.test.hpp"
#include "cpu/testing/a64.hpp"
#include "cpu/testing/guest.hpp"

namespace lichii::test {
namespace {

using namespace cpu;
using namespace a64;
constexpr u64 kCode = 2 * Arena::kGuard;
constexpr u64 kData = 4 * Arena::kGuard;

void NoOp(void*) noexcept {}

struct Tracker final : fault::GpuTracker {
    std::byte* page{};
    unsigned attempts{};

    bool Repair(u64 address, Access access) noexcept override {
        ++attempts;
        return attempts == 1 && address == kData + 64 && access == Access::Write && fault::AllowWrites(page);
    }
};

TEST_CASE("Only guest loads and stores run inside the CPU fault boundary", "[cpu]") {
    const auto memory = fault::ReservePage();
    REQUIRE(memory);
    const Arena arena{memory.get(), 32};
    auto* code = memory.get() + kCode;
    auto* data = memory.get() + kData;
    REQUIRE(fault::AllowReads(code));
    REQUIRE(fault::AllowWrites(code));
    const std::array program{ReadCounter(2), Svc(1),      Brk(2),     Load(0, 1), Svc(0),
                             kReturn,        Store(0, 1), Load(3, 1), Svc(0),     kReturn};
    std::memcpy(code, program.data(), sizeof program);
    const std::array entries{kCode, kCode + 24};
    const std::array modules{CodeImage{kCode, sizeof program, entries}};
    const ProcessConfig config{Model::CortexA57, Isa::A64, arena, modules};
    auto tracker = std::make_shared<Tracker>();
    tracker->page = data;
    auto conflict = fault::RegisterGpu({memory.get(), 33}, tracker);
    REQUIRE(conflict);
    REQUIRE_FALSE(Process::Create(config));
    conflict.reset();
    for (const bool ahead : {false, true}) {
        CAPTURE(ahead);
        auto process = RecompiledProcess::Create(config);
        REQUIRE(process);
        if (ahead)
            REQUIRE((*process)->CompileAhead());
        ScriptedHost host;
        auto thread = (*process)->NewThread(host);
        unsigned outside = 0;
        auto check_host = [&] {
            const auto result = fault::Run(arena, NoOp, nullptr);
            if (result && !*result)
                ++outside;
        };
        host.ticks = [&] {
            check_host();
            return 123;
        };
        host.poll = [&](Registers&) {
            check_host();
            return Next::Resume;
        };
        host.svc = [&](Registers&, u32 number) {
            check_host();
            return number == 1 ? Next::Resume : Next::Exit;
        };
        unsigned aborts = 0;
        host.raise = [&](Registers& r, const Exception& exception) {
            check_host();
            if (exception.kind == Exception::Kind::Breakpoint) {
                r.pc += 4;
                return Next::Resume;
            }
            if (fault::RegisterGpu(arena, tracker))
                ++aborts;
            r.pc = kCode + 16;
            return Next::Resume;
        };
        thread->RequestPoll();
        Registers r{.x = {42, kData + Arena::kGuard}, .pc = kCode};
        thread->Run(r);
        REQUIRE(host.exception);
        CHECK(host.exception->kind == Exception::Kind::DataAbort);
        CHECK(host.exception->access == Access::Read);
        CHECK(host.exception->address == kData + Arena::kGuard);
        CHECK(outside == 5);
        CHECK(aborts == 1);
        REQUIRE(fault::AllowReads(data));
        r = {.x = {42, kData + 64}, .pc = kCode + 24};
        thread->Run(r);
        REQUIRE(host.exception);
        CHECK(host.exception->kind == Exception::Kind::DataAbort);
        CHECK(host.exception->access == Access::Write);
        CHECK(host.exception->address == kData + 64);
        CHECK(outside == 6);
        CHECK(aborts == 2);
        host.exception.reset();
        tracker->attempts = 0;
        auto registration = fault::RegisterGpu(arena, tracker);
        REQUIRE(registration);
        r = {.x = {42, kData + 64}, .pc = kCode + 24};
        thread->Run(r);
        CHECK_FALSE(host.exception);
        CHECK(tracker->attempts == 1);
        CHECK(r.x[3] == 42);
        CHECK(outside == 7);
    }
}

} // namespace
} // namespace lichii::test
