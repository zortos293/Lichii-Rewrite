#include "gpu/nvn/objects/objects.hpp"

#include <array>
#include <limits>

#include <catch2/catch_test_macros.hpp>

namespace lichii::gpu::nvn {

TEST_CASE("NVN object storage respects the checked guest span") {
    std::array<std::byte, 128> bytes{};
    const Memory memory{0x100000000, bytes};
    CHECK(memory.View({memory.base - 1, 1}).empty());
    CHECK(memory.View({memory.base, ~u64{}}).empty());
    CHECK(memory.View({~u64{} - 3, 8}).empty());
    CHECK((Memory{~u64{} - 3, bytes}.View({~u64{} - 3, 8}).empty()));
    CHECK_FALSE(memory.Write(memory.base + 121, u64{1}));
    REQUIRE(memory.Write(memory.base + 120, u64{7}));
    CHECK(memory.Read<u64>(memory.base + 120) == 7);
}

TEST_CASE("Virtual GPU address reservations align without wrapping or reusing physical ranges") {
    constexpr u64 page = Pool::kPage;
    const Pool virt{PoolId{1}, {1, {0, 2 * page}, 0x221, 0}};
    const Pool physical{PoolId{2}, {1, {0x2000, page}, 0x10a, 0}};
    constexpr u64 start = 0x100002000;
    const auto backing = physical.GpuAddress(start);
    REQUIRE(backing == 0x100010000);
    const auto base = virt.GpuAddress(*backing + page);
    REQUIRE(base);
    CHECK(*base == 0x100020000);
    CHECK(physical.GpuAddress(*base + 2 * page) == 0x100040000);
    CHECK_FALSE(virt.Slice(1, 1024));
    CHECK_FALSE(virt.GpuAddress(~u64{}));
    CHECK_FALSE(virt.GpuAddress(-(2 * page)));
    CHECK_FALSE(physical.GpuAddress(-page));
    CHECK(virt.GpuAddress(-(3 * page)) == -(3 * page));
}

TEST_CASE("GPU pool bases preserve texture alignment without extending storage") {
    constexpr u64 page = Pool::kPage;
    const Pool pool{PoolId{1}, {1, {0x2000, 0xb1000}, Pool::kCpuUncached | Pool::kGpuCached, 0}};
    const auto base = pool.GpuAddress(0x10082a000);
    REQUIRE(base);
    CHECK(*base == 0x100830000);
    CHECK((*base + page) % page == 0);
    REQUIRE(pool.Slice(page, page));
    CHECK(pool.Slice(page, page)->address == 0x12000);
    CHECK_FALSE(pool.Slice(0xb1000, 1));

    const Pool virt{PoolId{2}, {1, {0, page}, Pool::kVirtual | Pool::kCpuNoAccess | Pool::kGpuCached, 0}};
    const auto next = virt.GpuAddress(*base + pool.description.storage.size);
    REQUIRE(next == 0x1008f0000);
    CHECK(pool.GpuAddress(*next + page) == 0x100900000);

    CHECK_FALSE(pool.GpuAddress(0));
    CHECK_FALSE(pool.GpuAddress(~u64{}));
    CHECK_FALSE(pool.GpuAddress(-(12 * page) + 1));
    CHECK(pool.GpuAddress(-(12 * page)) == -(12 * page));
}

TEST_CASE("NVN pool lifetime is independent of the builder and address reuse") {
    std::array<std::byte, 512> bytes{};
    const Memory memory{0x1000, bytes};
    Pools pools{memory};
    PoolBuilder builder{1, {0x1100, 256}, 3, 0};
    CHECK_FALSE(pools.Initialize(0x11ff, builder));
    REQUIRE(pools.Initialize(0x1000, builder));
    CHECK_FALSE(pools.Initialize(0x1000, builder));
    builder.storage.size = 1;
    const auto* pool = pools.Find(0x1000);
    REQUIRE(pool);
    const auto id = pool->id;
    REQUIRE(pool->Slice(252, 4));
    CHECK(pool->Slice(252, 4)->address == 0x11fc);
    CHECK_FALSE(pool->Slice(253, 4));
    CHECK_FALSE(pool->Slice(-1, 1));
    CHECK_FALSE(pool->Slice(std::numeric_limits<i64>::max(), ~u64{}));
    REQUIRE(memory.Write(0x1040, *pool));
    CHECK_FALSE(pools.Find(0x1040));
    REQUIRE(pools.Finalize(0x1000));
    CHECK_FALSE(pools.Finalize(0x1000));
    REQUIRE(pools.Initialize(0x1000, builder));
    CHECK(pools.Find(0x1000)->id != id);
    REQUIRE(memory.Write(0x1000, id));
    CHECK_FALSE(pools.Find(0x1000));
}

} // namespace lichii::gpu::nvn
