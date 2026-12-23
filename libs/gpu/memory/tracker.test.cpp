#include "gpu/memory/tracker.hpp"

#include "gpu/memory/arena.test.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <random>
#include <thread>

namespace lichii::gpu::memory {
namespace {

using P = os::MemoryPermission;
using T = os::MemoryType;
constexpr u64 kAddress = 0x20'0000;
constexpr PoolId kPool{7};

TEST_CASE("C2 repairs only watched U3 pages and drops the pool before address reuse") {
    test::Changes changes;
    auto arena =
        os::memory::Arena::Create(32, {.observer = &changes, .minimum_host_page = 16384, .direct_cpu = true});
    REQUIRE(arena);
    const cpu::Arena memory{arena->CpuBase(), 32};
    const auto page = arena->HostPage();
    REQUIRE_FALSE(Tracker::Create(memory, 1));
    auto tracker = Tracker::Create(memory, page);
    REQUIRE(tracker);
    changes.target = tracker.get();
    REQUIRE_FALSE(Tracker::Create(memory, page));
    const GuestRange range{kAddress, 2 * page};
    REQUIRE(arena->Map(kAddress, page, T::Normal, P::ReadWrite).Ok());
    REQUIRE(arena->Map(kAddress + page, page, T::Normal, P::ReadWrite).Ok());
    REQUIRE(arena->Map(kAddress + range.size, page, T::Normal, P::Read).Ok());
    {
        os::memory::Pins pins{*arena};
        const auto bytes = test::Writable(pins, range);
        REQUIRE(bytes.size() == range.size);
        CHECK_FALSE(tracker->Map(kPool, {kAddress, page / 2}, bytes.first(page / 2)));
        CHECK_FALSE(tracker->Map(kPool, {kAddress, page}, bytes.last(page)));
        CHECK_FALSE(tracker->Map(kPool, {kAddress + range.size, page},
                                 test::Writable(pins, {kAddress + range.size, page})));
        REQUIRE(tracker->Map(kPool, range, bytes));
        CHECK_FALSE(tracker->Map(PoolId{8}, range, bytes));
        CHECK_FALSE(arena->Protect(kAddress, page, P::Read).Ok());
    }
    const auto first = tracker->Resolve(kPool, 0, 4);
    const auto second = tracker->Resolve(kPool, page, 4);
    REQUIRE(first);
    REQUIRE(second);
    CHECK_FALSE(tracker->Resolve(kPool, 1, ~u64{}));
    CHECK_FALSE(tracker->Resolve(kPool, ~u64{}, 1));
    CHECK_FALSE(tracker->Resolve(kPool, 0, 0));
    REQUIRE(tracker->BeginCpu());
    CHECK_FALSE(tracker->BeginCpu());
    CHECK_FALSE(tracker->Resolve(kPool, 0, 4));
    const auto written = test::Write(memory, kAddress + page - 4, 42);
    REQUIRE(written);
    CHECK_FALSE(*written);
    const auto denied = test::Write(memory, kAddress + range.size, 33);
    REQUIRE(denied);
    REQUIRE(*denied);
    CHECK((*denied)->access == cpu::Access::Write);
    tracker->EndCpu();
    CHECK(arena->Read<u32>(kAddress + page - 4) == 42);
    CHECK(tracker->View(*first).empty());
    CHECK_FALSE(tracker->View(*second).empty());
    REQUIRE(tracker->BeginCpu());
    bool other_stored{};
    std::thread other{[&] {
        const auto result = test::Write(memory, kAddress + page, 17);
        other_stored = result && !*result;
    }};
    const auto same_page = test::Write(memory, kAddress + page + 4, 18);
    other.join();
    tracker->EndCpu();
    REQUIRE(other_stored);
    REQUIRE(same_page);
    REQUIRE_FALSE(*same_page);
    CHECK(tracker->View(*second).empty());
    CHECK(arena->Read<u32>(kAddress + page) == 17);
    CHECK(arena->Read<u32>(kAddress + page + 4) == 18);
    REQUIRE_FALSE(arena->Map(kAddress, page, T::Normal, P::ReadWrite).Ok());
    CHECK(changes.aborted == 1);
    CHECK(tracker->Contains(kPool));
    REQUIRE(tracker->BeginCpu());
    REQUIRE(arena->Protect(kAddress, page, P::Read).Ok());
    CHECK_FALSE(tracker->Contains(kPool));
    REQUIRE(tracker->BeginCpu());
    const auto revoked = test::Write(memory, kAddress, 99);
    REQUIRE(revoked);
    REQUIRE(*revoked);
    CHECK((*revoked)->address == kAddress);
    tracker->EndCpu();
    CHECK(arena->Read<u32>(kAddress) == 0);
    REQUIRE(arena->Unmap(kAddress, range.size).Ok());
    REQUIRE(changes.invalidated > 0);
    REQUIRE(arena->Map(kAddress, range.size, T::Normal, P::ReadWrite).Ok());
    CHECK(tracker->View(*second).empty());
    changes.target = nullptr;
    tracker.reset();
    CHECK(Tracker::Create(memory, page));
}

TEST_CASE("Range generation matches the newest overlapping byte write") {
    test::Changes changes;
    auto arena = os::memory::Arena::Create(32, {.observer = &changes, .direct_cpu = true});
    REQUIRE(arena);
    const auto page = arena->HostPage();
    auto tracker = Tracker::Create({arena->CpuBase(), 32}, page);
    REQUIRE(tracker);
    changes.target = tracker.get();
    REQUIRE(arena->Map(kAddress, page * 2, T::Normal, P::ReadWrite).Ok());
    os::memory::Pins pins{*arena};
    nvn::Pools pools{{kAddress, test::Writable(pins, {kAddress, 2 * page})}};
    const GuestRange storage{kAddress + page, page};
    REQUIRE(pools.Initialize(kAddress, {1, storage, 0, 0}));
    const auto pool = pools.Find(kAddress);
    REQUIRE(pool);
    REQUIRE(tracker->Map(pool->id, pool->description.storage, test::Writable(pins, storage)));
    const auto initial = tracker->Resolve(pool->id, 0, page);
    REQUIRE(initial);
    std::array<u64, 128> oracle{};
    oracle.fill(initial->generation);
    std::minstd_rand random{26};
    for (int i = 0; i < 2000; ++i) {
        const auto offset = random() % oracle.size();
        const auto size = 1 + random() % (oracle.size() - offset);
        tracker->Invalidate({storage.address + offset, size});
        const auto updated = tracker->Resolve(pool->id, offset, size);
        REQUIRE(updated);
        CHECK(updated->generation > *std::ranges::max_element(oracle));
        std::fill_n(oracle.data() + offset, size, updated->generation);
        const auto start = random() % oracle.size();
        const auto length = 1 + random() % (oracle.size() - start);
        const auto sample = tracker->Resolve(pool->id, start, length);
        REQUIRE(sample);
        CHECK(sample->generation == *std::max_element(oracle.data() + start, oracle.data() + start + length));
    }
    const auto retired = pools.Finalize(kAddress);
    REQUIRE(retired);
    tracker->BeginChange(storage);
    tracker->EndChange(true);
    REQUIRE(pools.Initialize(kAddress, {1, storage, 0, 0}));
    REQUIRE(pools.Find(kAddress));
    CHECK(pools.Find(kAddress)->id != retired->id);
    CHECK_FALSE(tracker->Contains(retired->id));
    changes.target = nullptr;
}

} // namespace
} // namespace lichii::gpu::memory
