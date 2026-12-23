#include <array>
#include <atomic>
#include <limits>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "cpu/fault/decode.hpp"
#include "cpu/fault/page.test.hpp"
#include "cpu/fault/platform.hpp"

namespace lichii::cpu::fault {
namespace {

TEST_CASE("Only recognized page fault records provide a direction") {
    CHECK(X64Access(14, 4) == Access::Read);
    CHECK(X64Access(14, 7) == Access::Write);
    CHECK(X64Access(14, 0x15) == Access::Execute);
    CHECK_FALSE(X64Access(13, 4));
    for (auto error : {0U, 2U, 12U, 0x16U, 0x24U, 0x44U})
        CHECK_FALSE(X64Access(14, error));

    CHECK(WindowsAccess(0) == Access::Read);
    CHECK(WindowsAccess(1) == Access::Write);
    CHECK(WindowsAccess(8) == Access::Execute);
    CHECK_FALSE(WindowsAccess(2));
    CHECK_FALSE(WindowsAccess(0x1'0000'0001));

    CHECK(ArmAccess(0x92000007) == Access::Read);
    CHECK(ArmAccess(0x9200004f) == Access::Write);
    CHECK(ArmAccess(0x8200000f) == Access::Execute);
    for (auto esr : {0U, 0x9600000fU, 0x92000010U, 0x92000021U, 0x9200040fU, 0x8200004fU})
        CHECK_FALSE(ArmAccess(esr));
}

TEST_CASE("Linux arm64 needs exactly one ESR in a bounded context chain") {
    std::array<u32, 12> records{0x46508001, 16, 0, 0, 0x45535201, 16, 0x9200004f, 0};
    const auto bytes = std::as_bytes(std::span{records});
    CHECK(ArmSignalAccess(bytes) == Access::Write);
    for (std::size_t length = 0; length < 40; ++length)
        CHECK_FALSE(ArmSignalAccess(bytes.first(length)));
    for (auto size : {0U, 8U, 15U, 17U, 32U, 0xfffffff0U}) {
        records[5] = size;
        CHECK_FALSE(ArmSignalAccess(bytes));
    }
    records[5] = 16;
    records[0] = 0x45535201;
    CHECK_FALSE(ArmSignalAccess(bytes));
    records[0] = 0;
    records[1] = 0;
    CHECK_FALSE(ArmSignalAccess(bytes));
}

struct TrackedPage final : GpuTracker {
    std::byte* page{};
    u64 offset{};
    Access access{};
    unsigned calls{};

    bool Repair(u64 guest_address, Access direction) noexcept override {
        ++calls;
        offset = guest_address;
        access = direction;
        return page && calls == 1 && AllowWrites(page);
    }
};

TEST_CASE("Guards, foreign addresses and unknown records never reach the GPU") {
    constexpr std::uintptr_t kBase = 0x1000'0000;
    constexpr std::uintptr_t kEnd = kBase + (u64{1} << 32);
    TrackedPage tracker;
    Frame frame{{reinterpret_cast<std::byte*>(kBase), 32}, &tracker};
    for (auto address : {kBase - Arena::kGuard, kBase - 1, kEnd, kEnd + Arena::kGuard,
                         std::numeric_limits<std::uintptr_t>::max()})
        CHECK(Dispatch(frame, address, Access::Write) == Action::Forward);
    CHECK(Dispatch(frame, kBase, {}) == Action::Forward);
    CHECK(Dispatch(frame, kBase, Access::Execute) == Action::Exit);
    CHECK(tracker.calls == 0);
    CHECK(Dispatch(frame, kBase, Access::Read) == Action::Exit);
    CHECK(tracker.offset == 0);
    CHECK(Dispatch(frame, kEnd - 1, Access::Write) == Action::Exit);
    CHECK(tracker.offset == kEnd - kBase - 1);
    CHECK(tracker.calls == 2);
}

void Read(void* data) noexcept {
    static_cast<void>(*static_cast<volatile u8*>(data));
}

void Write(void* data) noexcept {
    {
        const HostScope host;
        if (ExchangeFrame(nullptr) != nullptr)
            return;
    }
    *static_cast<volatile u8*>(data) = 42;
}

void Fetch(void* data) noexcept {
    reinterpret_cast<void (*)()>(data)();
}

void CheckFault(Arena arena, Entry entry, Access access) {
    const auto result = Run(arena, entry, arena.base + 64);
    REQUIRE(result);
    REQUIRE(result->has_value());
    CHECK((*result)->kind ==
          (access == Access::Execute ? Exception::Kind::InstructionAbort : Exception::Kind::DataAbort));
    CHECK((*result)->access == access);
    CHECK((*result)->address == 64);
}

struct Hold {
    std::atomic<bool> ready{};
    std::atomic<bool> proceed{};
    std::byte* address;

    static void Wait(void* context) noexcept {
        auto& hold = *static_cast<Hold*>(context);
        hold.ready.store(true);
        while (!hold.proceed.load())
            std::this_thread::yield();
        Write(hold.address);
    }
};

TEST_CASE("A scoped guest fault exits or retries a repaired page on the faulting thread") {
    const auto page = ReservePage();
    REQUIRE(page);
    const Arena arena{page.get(), 32};
    auto* address = arena.base + 64;
    auto tracker = std::make_shared<TrackedPage>();
    CHECK_FALSE(RegisterGpu({nullptr, 32}, tracker));
    CHECK_FALSE(RegisterGpu({arena.base, 31}, tracker));
    CHECK_FALSE(RegisterGpu({arena.base, 48}, tracker));
    CHECK_FALSE(RegisterGpu({reinterpret_cast<std::byte*>(~std::uintptr_t{}), 32}, tracker));
    CHECK_FALSE(RegisterGpu(arena, {}));

    CheckFault(arena, Read, Access::Read);
    REQUIRE(AllowReads(arena.base));
    CheckFault(arena, Write, Access::Write);
    auto registration = RegisterGpu(arena, tracker);
    REQUIRE(registration);
    CHECK_FALSE(RegisterGpu(arena, tracker));
    CHECK_FALSE(Run({arena.base, 33}, Read, address));
    CheckFault(arena, Fetch, Access::Execute);
    CHECK(tracker->calls == 0);
    CheckFault(arena, Write, Access::Write);
    CHECK(tracker->calls == 1);
    tracker->calls = 0;

    Hold hold{.address = address};
    tracker->page = arena.base;
    std::weak_ptr<TrackedPage> weak = tracker;
    tracker.reset();
    bool complete = false;
    std::thread worker([&] {
        const auto result = Run(arena, Hold::Wait, &hold);
        complete = result && !*result;
        hold.ready.store(true);
    });
    while (!hold.ready.load())
        std::this_thread::yield();
    registration.reset();
    auto retained = weak.lock();
    CHECK_FALSE(RegisterGpu(arena, std::make_shared<TrackedPage>()));
    hold.proceed.store(true);
    worker.join();
    REQUIRE(complete);
    REQUIRE(retained);
    CHECK(retained->calls == 1);
    CHECK(retained->access == Access::Write);
    CHECK(retained->offset == 64);
    CHECK(*address == std::byte{42});
    retained.reset();
    CHECK(weak.expired());
    REQUIRE(AllowReads(arena.base));
    CheckFault(arena, Write, Access::Write);
    CHECK(RegisterGpu(arena, std::make_shared<TrackedPage>()));
}

} // namespace
} // namespace lichii::cpu::fault
