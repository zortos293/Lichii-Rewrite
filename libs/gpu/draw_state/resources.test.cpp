#include "gpu/draw_state/resources.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <utility>

namespace lichii::gpu {
namespace {

TEST_CASE("A format describes the guest bytes in one texel or compression block") {
    using enum Format;
    CHECK_FALSE(BlockFor(Undefined));
    CHECK_FALSE(BlockFor(static_cast<Format>(0xffff)));

    constexpr std::array<u32, 24> bytes{1,  2, 4, 4, 4,  4, 4, 4,  4, 8, 12, 8,
                                        16, 4, 4, 8, 16, 4, 8, 16, 2, 4, 4,  8};
    static_assert(bytes.size() == std::to_underlying(D32FloatS8Uint));
    for (u16 i = 0; i < bytes.size(); ++i) {
        CAPTURE(i);
        CHECK((BlockFor(static_cast<Format>(i + 1)) == FormatBlock{1, 1, bytes[i]}));
    }

    for (auto format : {Bc1RgbUnorm, Bc1RgbSrgb, Bc1RgbaUnorm, Bc1RgbaSrgb, Bc4Unorm, Bc4Snorm, Etc2RgbUnorm,
                        Etc2RgbSrgb, Etc2RgbA1Unorm, Etc2RgbA1Srgb, EacR11Unorm, EacR11Snorm}) {
        CAPTURE(format);
        CHECK((BlockFor(format) == FormatBlock{4, 4, 8}));
    }
    for (auto format : {Bc2Unorm, Bc2Srgb, Bc3Unorm, Bc3Srgb, Bc5Unorm, Bc5Snorm, Bc6hUfloat, Bc6hSfloat,
                        Bc7Unorm, Bc7Srgb, Etc2RgbaUnorm, Etc2RgbaSrgb, EacRg11Unorm, EacRg11Snorm}) {
        CAPTURE(format);
        CHECK((BlockFor(format) == FormatBlock{4, 4, 16}));
    }
}

TEST_CASE("Both ASTC encodings cover the same footprint in 16 bytes") {
    using enum Format;
    struct Footprint {
        Format unorm, srgb;
        u32 width, height;
    };
    constexpr Footprint footprints[]{
        {Astc4x4Unorm, Astc4x4Srgb, 4, 4},       {Astc5x4Unorm, Astc5x4Srgb, 5, 4},
        {Astc5x5Unorm, Astc5x5Srgb, 5, 5},       {Astc6x5Unorm, Astc6x5Srgb, 6, 5},
        {Astc6x6Unorm, Astc6x6Srgb, 6, 6},       {Astc8x5Unorm, Astc8x5Srgb, 8, 5},
        {Astc8x6Unorm, Astc8x6Srgb, 8, 6},       {Astc8x8Unorm, Astc8x8Srgb, 8, 8},
        {Astc10x5Unorm, Astc10x5Srgb, 10, 5},    {Astc10x6Unorm, Astc10x6Srgb, 10, 6},
        {Astc10x8Unorm, Astc10x8Srgb, 10, 8},    {Astc10x10Unorm, Astc10x10Srgb, 10, 10},
        {Astc12x10Unorm, Astc12x10Srgb, 12, 10}, {Astc12x12Unorm, Astc12x12Srgb, 12, 12},
    };
    for (auto [unorm, srgb, width, height] : footprints) {
        CAPTURE(width, height);
        CHECK((BlockFor(unorm) == FormatBlock{width, height, 16}));
        CHECK(BlockFor(srgb) == BlockFor(unorm));
    }
}

TEST_CASE("The guest hint and resolved GOB order vary independently on the same storage") {
    const ImageView original{{PoolId{2}, 0, 8192, 3}, Format::Bc7Unorm, {64, 64}, BlockLinear{1, 0}};
    CHECK(std::get<BlockLinear>(original.layout).gob_order == GobOrder::Maxwell);
    CHECK_FALSE(std::get<BlockLinear>(original.layout).load_store_hint);

    auto hinted = original;
    std::get<BlockLinear>(hinted.layout).load_store_hint = true;
    auto native = hinted;
    std::get<BlockLinear>(native.layout).gob_order = GobOrder::Ampere;
    CHECK(hinted != original);
    CHECK(native != hinted);
    CHECK(native.storage == original.storage);
    const Binding binding{0, 1, 0, SampledImage{native, SamplerId{7}}};
    CHECK(std::get<SampledImage>(binding.resource).image == native);

    auto changed = native;
    ++changed.storage.generation;
    CHECK(changed != native);
    changed = native;
    changed.format = Format::Bc7Srgb;
    CHECK(changed != native);
    changed = native;
    ++changed.base_mip;
    CHECK(changed != native);
}

TEST_CASE("An identity-only sampled image differs from an explicit default sampler") {
    const ImageView image{{PoolId{3}, 0, 64, 1}, Format::Rgba8Unorm, {4, 4}, Linear{16}};
    const SampledImage unresolved{image, SamplerId{7}};
    CHECK_FALSE(unresolved.description);
    const SampledImage resolved{image, unresolved.sampler, SamplerDescription{}};
    CHECK(resolved != unresolved);
    REQUIRE(resolved.description);
    CHECK((*resolved.description == SamplerDescription{SamplerFilter::Nearest,
                                                       SamplerFilter::Nearest,
                                                       SamplerMipFilter::None,
                                                       SamplerAddress::Repeat,
                                                       SamplerAddress::Repeat,
                                                       SamplerAddress::Repeat,
                                                       0,
                                                       1000,
                                                       0,
                                                       {0, 0, 0, 0}}));
}

TEST_CASE("A binding keeps its sampler settings after the source changes and expires") {
    const ImageView image{{PoolId{3}, 0, 64, 1}, Format::Rgba8Unorm, {4, 4}, Linear{16}};
    const SamplerDescription settings{.min_filter = SamplerFilter::Linear,
                                      .mip_filter = SamplerMipFilter::Linear,
                                      .address_u = SamplerAddress::MirroredRepeat,
                                      .address_v = SamplerAddress::ClampToEdge,
                                      .address_w = SamplerAddress::ClampToBorder,
                                      .lod_min = 0.5f,
                                      .lod_max = 3,
                                      .lod_bias = -0.25f,
                                      .border_color = {0, 1, 0, 1}};
    const auto binding = [&] {
        SampledImage source{image, SamplerId{9}, settings};
        Binding copy{0, 1, 0, source};
        source.description->border_color[1] = 0;
        CHECK(source != std::get<SampledImage>(copy.resource));
        return copy;
    }();
    const auto& snapshot = std::get<SampledImage>(binding.resource);
    CHECK((snapshot == SampledImage{image, SamplerId{9}, settings}));
    CHECK((snapshot != SampledImage{image, SamplerId{10}, settings}));
}

TEST_CASE("An explicit null sampled image carries sampler settings without guest storage") {
    SamplerDescription sampler{.address_u = SamplerAddress::ClampToBorder, .border_color = {0, 1, 0, 1}};
    const Binding binding{1, 34, 0, NullSampledImage{sampler}};
    sampler.border_color = {};
    const auto& snapshot = std::get<NullSampledImage>(binding.resource);
    CHECK(snapshot.description.address_u == SamplerAddress::ClampToBorder);
    CHECK((snapshot.description.border_color == std::array<f32, 4>{0, 1, 0, 1}));
    CHECK(snapshot != NullSampledImage{sampler});

    const Binding unresolved{1, 34, 0, SampledImage{}};
    CHECK_FALSE(std::holds_alternative<NullSampledImage>(unresolved.resource));
    CHECK_FALSE(std::holds_alternative<NullSampledImage>(Binding{}.resource));
}

} // namespace
} // namespace lichii::gpu
