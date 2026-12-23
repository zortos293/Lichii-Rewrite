#include "gpu/nvn/api/bindings.hpp"

#include <type_traits>

#include <catch2/catch_test_macros.hpp>

#include "base/unimplemented.hpp"

namespace lichii::gpu::nvn {

static_assert(std::is_same_v<a32::BufferGetSize::Signature, u32(a32::Ptr<const NVNbuffer>)>);
static_assert(std::is_same_v<a64::BufferGetSize::Signature, u64(a64::Ptr<const NVNbuffer>)>);
static_assert(std::is_same_v<a32::WindowBuilderSetTextures::Signature,
                             void(a32::Ptr<NVNwindowBuilder>, i32, a32::Ptr<const a32::Ptr<NVNtexture>>)>);

TEST_CASE("NVN resolves every hook and route, refusing unknown names") {
    REQUIRE(kNames.size() == 677);
    for (std::size_t i = 0; i < kNames.size(); ++i) {
        CHECK((Resolve(kNames[i]) == static_cast<Function>(i)));
    }
    CHECK((Resolve("nvnBootstrapLoader") == a64::BootstrapLoader::kFunction));
    CHECK((Resolve("nvnDeviceGetProcAddress") == a32::DeviceGetProcAddress::kFunction));
    const auto unknown = Resolve("nvnMissingCall");
    REQUIRE_FALSE(unknown);
    CHECK(unknown.error() == "nvnMissingCall");
    CHECK(UnimplementedCalls() == std::vector<UnimplementedCall>{{"nvnMissingCall", 1}});
}

TEST_CASE("NVN uses the guest pointer and size widths") {
    Frame<u32> narrow{{0x80000000, 2, 0xfffffffd, 0xffffffff}};
    a32::BufferBuilderSetStorage small{};
    REQUIRE(a32::BufferBuilderSetStorage::Decode(narrow, small));
    CHECK(small.b.address == 0x80000000);
    CHECK(small.offset == -3);
    CHECK(small.size == 0xffffffff);

    Frame<u64> wide{{0x100000000, 2, 0x1fffffffd, 0x1ffffffff}};
    a64::BufferBuilderSetStorage large{};
    REQUIRE(a64::BufferBuilderSetStorage::Decode(wide, large));
    CHECK(large.b.address == 0x100000000);
    CHECK(large.offset == 0x1fffffffd);
    CHECK(large.size == 0x1ffffffff);
}

TEST_CASE("AAPCS32 aligns register pairs and stack double words") {
    const u32 words[]{1, 2, 3, 0xfeed, 0xfffffffc, 0xffffffff};
    Frame<u32> frame{{42, 0xfeed, 5, 6}, {}, std::as_bytes(std::span{words})};
    a32::CommandBufferMultiDrawMeshTasksIndirectCount draw{};
    REQUIRE(decltype(draw)::Decode(frame, draw));
    CHECK(draw.ind == 0x600000005);
    CHECK(draw.count == 0x200000001);
    CHECK(draw.max == 3);
    CHECK(draw.stride == -4);
    frame.stack = frame.stack.first(23);
    CHECK_FALSE(decltype(draw)::Decode(frame, draw));
}

TEST_CASE("NVN floats use independent registers and booleans use only the low byte") {
    Frame<u64> frame{{42, 0x100, 7, 8}, {0.5f}};
    a64::CommandBufferClearDepthStencil clear{};
    REQUIRE(decltype(clear)::Decode(frame, clear));
    CHECK(clear.depth == 0.5f);
    CHECK_FALSE(clear.depth_mask);
    CHECK(clear.stencil == 7);
    CHECK(clear.stencil_mask == 8);
    frame.core[1] = 0x180;
    REQUIRE(decltype(clear)::Decode(frame, clear));
    CHECK(clear.depth_mask);
}

TEST_CASE("HDR metadata spills after eight floats on A64 but fits in A32 VFP") {
    const f32 stack[]{1, 0, 9, 0};
    Frame<u64> wide{{42}, {}, std::as_bytes(std::span{stack})};
    a64::WindowSetHdrDisplayMetadata a{};
    REQUIRE(decltype(a)::Decode(wide, a));
    CHECK(a.min == 1);
    CHECK(a.max == 9);

    Frame<u32> narrow{};
    narrow.fp[8] = 2;
    narrow.fp[9] = 8;
    a32::WindowSetHdrDisplayMetadata b{};
    REQUIRE(decltype(b)::Decode(narrow, b));
    CHECK(b.min == 2);
    CHECK(b.max == 8);
}

} // namespace lichii::gpu::nvn
