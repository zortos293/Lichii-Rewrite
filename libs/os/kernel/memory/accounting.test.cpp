// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors

#include "os/kernel/memory/memory.hpp"

#include <barrier>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "os/kernel/kernel.results.hpp"

namespace lichii::os::memory {
namespace {

using namespace result::svc;
using P = MemoryPermission;
using T = MemoryType;
constexpr u64 kMiB = 1 << 20;
constexpr u64 kGiB = 1 << 30;
constexpr auto kPhysical = LimitableResource::PhysicalMemory;

void Load(Arena& arena, u64 image = 55 * kMiB) {
    REQUIRE(arena.Map(128 * kMiB, image, T::Code, P::ReadExecute).Ok());
    REQUIRE(arena.Map(arena.Regions().stack.End() - kMiB, kMiB, T::Stack, P::ReadWrite).Ok());
}

TEST_CASE("Heap charges actual image and stack pages plus successful growth") {
    auto arena = Arena::Create(39);
    REQUIRE(arena);
    Load(*arena);
    const u64 base = arena->Regions().heap.address;
    CHECK(arena->Accounting().total == 3285 * kMiB);
    CHECK(arena->Accounting().used == 56 * kMiB);
    REQUIRE(arena->SetHeapSize(3200 * kMiB).Ok());
    CHECK(arena->Accounting().used == 3256 * kMiB);
    CHECK(arena->Query(base).type == T::Normal);
    REQUIRE(arena->SetHeapSize(3228 * kMiB).Ok());
    CHECK(arena->SetHeapSize(3230 * kMiB) == kLimitReached);
    CHECK(arena->Accounting().heap == 3228 * kMiB);
    REQUIRE(arena->SetHeapSize(3228 * kMiB).Ok());
    CHECK(arena->SetHeapSize(8 * kGiB) == kInvalidSize);
    CHECK(arena->SetHeapSize(3200 * kMiB + 1) == kInvalidSize);
    CHECK(arena->SetHeapSize(~u64{0}) == kInvalidSize);
    REQUIRE(arena->SetHeapSize(0).Ok());
    CHECK(arena->Query(base).type == T::Free);
    auto limits = arena->Limits();
    CHECK(limits->Current(kPhysical) == 56 * kMiB);
    arena.reset();
    CHECK(limits->Current(kPhysical) == 0);
    for (auto [gb, mib] : {std::pair{4u, 3285u}, {6u, 4916u}, {8u, 6964u}}) {
        arena = Arena::Create(39, {.memory_gb = gb, .heap_max = 3000 * kMiB});
        REQUIRE(arena);
        CHECK(arena->Accounting().total == mib * kMiB);
        CHECK(arena->SetHeapSize(3200 * kMiB) == kOutOfMemory);
    }
}

TEST_CASE("Large layouts and both 32-bit layouts report reachable memory") {
    for (auto platform : {Platform::Switch, Platform::Switch2}) {
        auto arena = Arena::Create(39, {.platform = platform, .memory_gb = 12});
        REQUIRE(arena);
        CHECK(arena->Regions().heap.size == 12 * kGiB);
        CHECK(arena->Accounting().total == (platform == Platform::Switch2 ? 9152 * kMiB : 10 * kGiB));
        REQUIRE(arena->SetHeapSize(8500 * kMiB).Ok());
        CHECK(arena->Query(arena->Regions().heap.address + 8499 * kMiB).type == T::Normal);
        CHECK(arena->SetHeapSize(12 * kGiB) == kInvalidSize);
    }
    for (bool alias : {false, true}) {
        auto arena = Arena::Create(32, {.alias32 = alias});
        REQUIRE(arena);
        Load(*arena, 22 * kMiB);
        CHECK(arena->Accounting().total == (alias ? kGiB : 2 * kGiB));
        CHECK(arena->Accounting().used == 23 * kMiB);
        CHECK(arena->SetHeapSize(3260 * kMiB) == kOutOfMemory);
        CHECK(arena->SetHeapSize((alias ? 1000 : 2022) * kMiB).Ok());
    }
    auto arena = Arena::Create(32, {.system_resource = 1100 * kMiB});
    REQUIRE(arena);
    Load(*arena, 22 * kMiB);
    CHECK(arena->Accounting().total == 1123 * kMiB);
    CHECK(arena->Accounting().used == 1123 * kMiB);
}

TEST_CASE("Physical pages and heap draw from one budget, with holes and overlap") {
    auto arena = Arena::Create(39);
    REQUIRE(arena);
    const auto alias = arena->Regions().alias;
    const u64 a = alias.address;
    CHECK(arena->MapPhysical(a, kPage) == kInvalidState);
    CHECK(arena->UnmapPhysical(a, kPage) == kInvalidState);
    arena = Arena::Create(39, {.system_resource = 64 * kMiB});
    REQUIRE(arena);
    Load(*arena);
    const auto usage = arena->Accounting();
    CHECK(usage.total - usage.system_resource == 3221 * kMiB);
    CHECK(usage.used == 120 * kMiB);
    CHECK(usage.used - usage.system_resource == 56 * kMiB);
    CHECK(arena->SetHeapSize(3200 * kMiB) == kLimitReached);
    REQUIRE(arena->SetHeapSize(3164 * kMiB).Ok());
    CHECK(arena->MapPhysical(a, 2 * kMiB) == kLimitReached);
    REQUIRE(arena->SetHeapSize(0).Ok());
    REQUIRE(arena->MapPhysical(a, 2 * kMiB).Ok());
    REQUIRE(arena->MapPhysical(a + kMiB, 2 * kMiB).Ok());
    REQUIRE(arena->MapPhysical(a, 3 * kMiB).Ok());
    CHECK(arena->Accounting().physical == 3 * kMiB);
    CHECK(arena->SetHeapSize(3164 * kMiB) == kLimitReached);
    REQUIRE(arena->UnmapPhysical(a, 4 * kMiB).Ok());
    REQUIRE(arena->UnmapPhysical(a, 4 * kMiB).Ok());
    CHECK(arena->Accounting().physical == 0);
    CHECK(arena->MapPhysical(a + 1, kPage) == kInvalidAddress);
    CHECK(arena->MapPhysical(a, 0) == kInvalidSize);
    CHECK(arena->MapPhysical(a, 1) == kInvalidSize);
    CHECK(arena->MapPhysical(0 - kPage, 2 * kPage) == kInvalidMemoryRegion);
    CHECK(arena->MapPhysical(arena->Regions().heap.address, kPage) == kInvalidMemoryRegion);
    CHECK(arena->MapPhysical(alias.End() - kPage, 2 * kPage) == kInvalidMemoryRegion);
}

TEST_CASE("Failed physical growth rolls back earlier holes but not existing pages") {
    for (auto page : {kPage, 4 * kPage, 16 * kPage}) {
        auto limits = MakeRef<ResourceLimit>();
        REQUIRE(limits->SetLimit(kPhysical, 3 * kPage));
        auto arena =
            Arena::Create(39, {.system_resource = kPage, .limits = limits, .minimum_host_page = page});
        REQUIRE(arena);
        const u64 a = arena->Regions().alias.address;
        REQUIRE(arena->MapPhysical(a + kPage, kPage).Ok());
        REQUIRE(arena->Write<u32>(a + kPage, 0x12345678));
        CHECK(arena->MapPhysical(a, 3 * kPage) == kLimitReached);
        CHECK(arena->Accounting().physical == kPage);
        CHECK(limits->Peak(kPhysical) == 3 * kPage);
        CHECK(limits->Current(kPhysical) == 2 * kPage);
        CHECK(arena->Query(a).type == T::Free);
        CHECK(arena->Query(a + 2 * kPage).type == T::Free);
        REQUIRE(limits->SetLimit(kPhysical, 6 * kPage));
        REQUIRE(arena->MapPhysical(a, 3 * kPage).Ok());
        CHECK(arena->Read<u32>(a) == 0);
        CHECK(arena->Read<u32>(a + kPage) == 0x12345678);
        CHECK(arena->Read<u32>(a + 2 * kPage) == 0);
        REQUIRE(arena->SetAttribute(a + kPage, kPage, kUncached, kUncached).Ok());
        CHECK(arena->UnmapPhysical(a, 3 * kPage) == kInvalidCurrentMemory);
        CHECK(arena->Accounting().physical == 3 * kPage);
        REQUIRE(arena->SetAttribute(a + kPage, kPage, kUncached, 0).Ok());
        REQUIRE(arena->Protect(a, kPage, P::Read).Ok());
        CHECK(arena->UnmapPhysical(a, 3 * kPage).Ok());
    }
}

TEST_CASE("A measured host budget trims only extra memory above the console pool") {
    CHECK(FitBudget(3000 * kMiB, 300 * kMiB) == 2600 * kMiB);
    CHECK(FitBudget(8000 * kMiB, 1000 * kMiB) == 7744 * kMiB);
    CHECK(FitBudget(100 * kMiB, 100 * kMiB) == kGiB);
    auto arena = Arena::Create(39, {.memory_gb = 8, .fit_budget = FitBudget(5000 * kMiB, 300 * kMiB)});
    REQUIRE(arena);
    Load(*arena);
    CHECK(arena->Accounting().total == 4600 * kMiB);
    CHECK(arena->SetHeapSize(4546 * kMiB) == kLimitReached);
    CHECK(arena->SetHeapSize(4544 * kMiB).Ok());
    arena = Arena::Create(39, {.memory_gb = 8, .fit_budget = kGiB});
    REQUIRE(arena);
    CHECK(arena->Accounting().total == 3285 * kMiB);
    arena = Arena::Create(39, {.platform = Platform::Switch2, .fit_budget = kGiB});
    REQUIRE(arena);
    CHECK(arena->Accounting().total == 9152 * kMiB);
}

TEST_CASE("Concurrent growth cannot spend the last 2 MiB twice") {
    auto limits = MakeRef<ResourceLimit>();
    REQUIRE(limits->SetLimit(kPhysical, 4 * kMiB));
    auto arena = Arena::Create(39, {.system_resource = 2 * kMiB, .limits = limits});
    REQUIRE(arena);
    const u64 address = arena->Regions().alias.address;
    for (int i = 0; i < 50; ++i) {
        std::barrier ready{2};
        Result heap;
        std::thread thread([&] {
            ready.arrive_and_wait();
            heap = arena->SetHeapSize(2 * kMiB);
        });
        ready.arrive_and_wait();
        const auto physical = arena->MapPhysical(address, 2 * kMiB);
        thread.join();
        CHECK(heap == (physical.Ok() ? kLimitReached : kSuccess));
        CHECK(physical == (heap.Ok() ? kLimitReached : kSuccess));
        CHECK(arena->Accounting().used == 4 * kMiB);
        REQUIRE(arena->SetHeapSize(0).Ok());
        REQUIRE(arena->UnmapPhysical(address, 2 * kMiB).Ok());
    }
}

} // namespace
} // namespace lichii::os::memory
