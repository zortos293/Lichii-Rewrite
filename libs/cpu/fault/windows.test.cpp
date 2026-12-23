#include "cpu/fault/page.test.hpp"

#include <catch2/catch_test_macros.hpp>

#include "cpu/fault/windows.hpp"

namespace lichii::cpu::fault {

TEST_CASE("Only continuable access violations with both parameters are handled") {
    constexpr std::uintptr_t kBase = 0x1000'0000;
    Frame frame{{reinterpret_cast<std::byte*>(kBase), 32}, nullptr};
    EXCEPTION_RECORD record{};
    CONTEXT context{};
    EXCEPTION_POINTERS pointers{&record, &context};
    record.ExceptionInformation[1] = kBase;
    record.NumberParameters = 2;
    CHECK(DispatchException(frame, &pointers) == Action::Forward);
    record.ExceptionCode = EXCEPTION_ACCESS_VIOLATION;
    CHECK(DispatchException(frame, &pointers) == Action::Exit);
    record.ExceptionFlags = EXCEPTION_NONCONTINUABLE;
    CHECK(DispatchException(frame, &pointers) == Action::Forward);
    record.ExceptionFlags = 0;
    for (auto count : {0U, 1U, 3U}) {
        record.NumberParameters = count;
        CHECK(DispatchException(frame, &pointers) == Action::Forward);
    }
    record.NumberParameters = 2;
    record.ExceptionInformation[0] = 2;
    CHECK(DispatchException(frame, &pointers) == Action::Forward);
    CHECK(DispatchException(frame, nullptr) == Action::Forward);
}

Page ReservePage() {
    auto* base = static_cast<std::byte*>(VirtualAlloc(nullptr, kReservation, MEM_RESERVE, PAGE_NOACCESS));
    return Page(base ? base + Arena::kGuard : nullptr);
}

void Release::operator()(std::byte* base) const {
    VirtualFree(base - Arena::kGuard, 0, MEM_RELEASE);
}

bool AllowReads(std::byte* page) {
    DWORD previous;
    return VirtualAlloc(page, Arena::kGuard, MEM_COMMIT, PAGE_READONLY) &&
           VirtualProtect(page, Arena::kGuard, PAGE_READONLY, &previous);
}

bool AllowWrites(std::byte* page) {
    DWORD previous;
    return VirtualProtect(page, Arena::kGuard, PAGE_READWRITE, &previous);
}

} // namespace lichii::cpu::fault
