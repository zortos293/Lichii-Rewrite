#include "cpu/fault/page.test.hpp"

#include <sys/mman.h>

#include <catch2/catch_test_macros.hpp>

#include "cpu/fault/posix.hpp"

namespace lichii::cpu::fault {

TEST_CASE("Missing contexts and non-memory signals are forwarded") {
    Frame frame{{reinterpret_cast<std::byte*>(0x1000'0000), 32}, nullptr};
    siginfo_t info{};
    info.si_signo = SIGSEGV;
    info.si_addr = frame.arena.base;
    ucontext_t context{};
    CHECK(DispatchSignal(frame, SIGSEGV, &info, &context) == Action::Forward);
    info.si_code = SEGV_ACCERR;
    CHECK(DispatchSignal(frame, SIGBUS, &info, &context) == Action::Forward);
    CHECK(DispatchSignal(frame, SIGSEGV, &info, nullptr) == Action::Forward);
    CHECK(DispatchSignal(frame, SIGSEGV, nullptr, &context) == Action::Forward);
    CHECK(DispatchSignal(frame, SIGSEGV, &info, &context) == Action::Forward);
}

Page ReservePage() {
    void* base = mmap(nullptr, kReservation, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return Page(base == MAP_FAILED ? nullptr : static_cast<std::byte*>(base) + Arena::kGuard);
}

void Release::operator()(std::byte* base) const {
    munmap(base - Arena::kGuard, kReservation);
}

bool AllowReads(std::byte* page) {
    return mprotect(page, Arena::kGuard, PROT_READ) == 0;
}

bool AllowWrites(std::byte* page) {
    return mprotect(page, Arena::kGuard, PROT_READ | PROT_WRITE) == 0;
}

} // namespace lichii::cpu::fault
