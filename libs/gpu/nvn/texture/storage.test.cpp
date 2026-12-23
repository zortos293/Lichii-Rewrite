// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Amberlith contributors
#include "gpu/nvn/texture/texture.hpp"

#include <catch2/catch_test_macros.hpp>

#include "gpu/image/layout.hpp"

namespace lichii::gpu::nvn {

TEST_CASE("Amberlith image shapes match ScarletNX storage and tile choices") {
    struct Example {
        i32 width, height, depth, target, levels, format, flags;
        u64 size, alignment, stride;
        u8 tile_height, tile_depth;
    };
    constexpr Example examples[]{
        {64, 64, 1, 1, 1, 0x25, 0, 16384, 512, 0, 3, 0},
        {64, 64, 1, 1, 3, 0x25, 0, 21504, 512, 0, 3, 0},
        {16, 16, 1, 1, 1, 0x25, 0, 1024, 512, 0, 1, 0},
        {64, 1, 1, 0, 1, 0x25, 0, 2048, 512, 0, 0, 0},
        {16, 16, 3, 4, 1, 0x25, 0, 3072, 512, 1024, 1, 0},
        {16, 16, 4, 2, 1, 0x25, 0, 4096, 512, 0, 0, 2},
        {1280, 720, 1, 1, 1, 0x25, 1, 3932160, 512, 0, 4, 0},
        {80, 35, 5, 4, 4, 0x9a, 0, 143360, 512, 28672, 2, 0},
        {16, 16, 1, 1, 1, 0x34, 0, 65536, 65536, 0, 1, 0},
        {48, 24, 5, 4, 3, 0x9a, 8, 65536, 65536, 10240, 2, 0},
    };
    for (const auto& e : examples) {
        CAPTURE(e.width, e.height, e.depth, e.target, e.levels, e.flags);
        const auto storage = DescribeTexture({.flags = e.flags,
                                              .target = e.target,
                                              .format = e.format,
                                              .width = e.width,
                                              .height = e.height,
                                              .depth = e.depth,
                                              .levels = e.levels});
        REQUIRE(storage);
        const auto& view = storage->image;
        CHECK(view.storage.size == e.size);
        CHECK(storage->alignment == e.alignment);
        CHECK(view.layer_stride == e.stride);
        CHECK(view.layers == static_cast<u32>(e.target == 4 ? e.depth : 1));
        CHECK(view.extent.depth == static_cast<u32>(e.target == 2 ? e.depth : 1));
        CHECK(std::get<BlockLinear>(view.layout) == BlockLinear{e.tile_height, e.tile_depth});
        const auto last = image::DescribeMip(view, view.levels - 1);
        REQUIRE(last);
        CHECK(last->offset + last->guest_bytes == last->chain_bytes);
    }
}

TEST_CASE("Packed D24S8 reserves a depth page without compressing the active texels") {
    TextureBuilder builder{.format = 0x35, .width = 64, .height = 64};
    const auto storage = DescribeTexture(builder);
    REQUIRE(storage);
    CHECK(storage->image.format == Format::D24UnormS8Uint);
    CHECK(storage->image.storage.size == 65536);
    CHECK(storage->alignment == 65536);
    CHECK(storage->kind == 0x46);
    CHECK(storage->zcull == 352);
    const auto layout = image::DescribeMip(storage->image);
    REQUIRE(layout);
    CHECK(layout->guest_bytes == 16384);
    builder.flags = TextureBuilder::kCompressible;
    CHECK(DescribeTexture(builder).error() == Error::Unsupported);
}

TEST_CASE("Four-sample RGBA8 keeps logical bounds and tiles the expanded grid") {
    const TextureBuilder builder{.target = 5, .format = 0x25, .width = 16, .height = 16, .samples = 4};
    const auto storage = DescribeTexture(builder);
    REQUIRE(storage);
    const auto& image = storage->image;
    CHECK(image.extent == Extent{16, 16});
    CHECK(image.samples == 4);
    CHECK(std::get<BlockLinear>(image.layout) == BlockLinear{2, 0});
    CHECK(image.storage.size == 4096);
    CHECK(storage->alignment == 512);
    CHECK(storage->kind == 0xfe);
    auto invalid = builder;
    SECTION("missing samples") {
        invalid.samples = 0;
    }
    SECTION("two samples") {
        invalid.samples = 2;
    }
    SECTION("integer") {
        invalid.format = 0x27;
    }
    SECTION("depth") {
        invalid.format = 0x34;
    }
    SECTION("volume") {
        invalid.depth = 2;
    }
    SECTION("mips") {
        invalid.levels = 2;
    }
    SECTION("linear") {
        invalid.flags = 0x10;
    }
    SECTION("compression") {
        invalid.flags = TextureBuilder::kCompressible;
    }
    CHECK_FALSE(DescribeTexture(invalid));
}

TEST_CASE("Storage rejects bad extents, mip chains, pitch and unsupported layout features") {
    TextureBuilder b{.format = 0x25, .width = 19, .height = 5};
    b.flags = 0x10;
    auto storage = DescribeTexture(b);
    REQUIRE(storage);
    CHECK(storage->image.storage.size == 480);
    CHECK(storage->alignment == 32);
    CHECK(std::get<Linear>(storage->image.layout).row_pitch == 96);
    b.flags = 0x40;
    storage = DescribeTexture(b);
    REQUIRE(storage);
    CHECK(storage->image.storage.size == 640);
    CHECK(storage->alignment == 128);
    b.stride = 127;
    CHECK_FALSE(DescribeTexture(b));
    b.stride = 0x7fffffffffffff80;
    CHECK_FALSE(DescribeTexture(b));
    b.stride = 0;
    b.flags = 0;
    b.levels = 6;
    CHECK_FALSE(DescribeTexture(b));
    b.levels = 1;
    b.width = -1;
    CHECK_FALSE(DescribeTexture(b));
    b.width = 0;
    CHECK_FALSE(DescribeTexture(b));
    b.width = 0x7fffffff;
    CHECK_FALSE(DescribeTexture(b));
    b.width = 64;
    b.packaged_layout = 0x100f;
    CHECK_FALSE(DescribeTexture(b));
    b.packaged_layout = 0;
    b.samples = 4;
    CHECK(DescribeTexture(b).error() == Error::Unsupported);
    b.samples = 0;
    b.flags = 0x100000;
    CHECK(DescribeTexture(b).error() == Error::Unsupported);
    b.flags = 0;
    b.format = 0x10025;
    CHECK(DescribeTexture(b).error() == Error::Unsupported);
}

} // namespace lichii::gpu::nvn
