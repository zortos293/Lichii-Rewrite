#pragma once

#include "base/types.hpp"

#include <array>
#include <optional>
#include <span>
#include <variant>

namespace lichii::gpu {

enum class PoolId : u64 {};
enum class ProgramKey : u64 {};
enum class ShaderHash : u64 {};
enum class SamplerId : u64 {};
enum class QueueId : u32 {};
enum class SubmissionId : u64 {};
enum class SyncpointId : u32 {};
enum class DisplayId : u32 {};

struct GuestRange {
    u64 address;
    u64 size;
};

struct BufferRange {
    PoolId pool;
    u64 offset;
    u64 size;
    u64 generation;
    bool operator==(const BufferRange&) const = default;
};

struct Submission {
    QueueId queue;
    SubmissionId id;
};

enum class Format : u16 {
    Undefined,
    R8Unorm,
    Rg8Unorm,
    Rgba8Unorm,
    Rgba8Srgb,
    Bgra8Unorm,
    Bgra8Srgb,
    R32Uint,
    R32Sint,
    R32Float,
    Rg32Float,
    Rgb32Float,
    Rgba16Float,
    Rgba32Float,
    Rgba8Snorm,
    Rgba8Uint,
    Rgba16Uint,
    Rgba32Uint,
    Rgba8Sint,
    Rgba16Sint,
    Rgba32Sint,
    D16Unorm,
    D24UnormS8Uint,
    D32Float,
    D32FloatS8Uint,
    Bc1RgbUnorm,
    Bc1RgbSrgb,
    Bc1RgbaUnorm,
    Bc1RgbaSrgb,
    Bc2Unorm,
    Bc2Srgb,
    Bc3Unorm,
    Bc3Srgb,
    Bc4Unorm,
    Bc4Snorm,
    Bc5Unorm,
    Bc5Snorm,
    Bc6hUfloat,
    Bc6hSfloat,
    Bc7Unorm,
    Bc7Srgb,
    Astc4x4Unorm,
    Astc4x4Srgb,
    Astc5x4Unorm,
    Astc5x4Srgb,
    Astc5x5Unorm,
    Astc5x5Srgb,
    Astc6x5Unorm,
    Astc6x5Srgb,
    Astc6x6Unorm,
    Astc6x6Srgb,
    Astc8x5Unorm,
    Astc8x5Srgb,
    Astc8x6Unorm,
    Astc8x6Srgb,
    Astc8x8Unorm,
    Astc8x8Srgb,
    Astc10x5Unorm,
    Astc10x5Srgb,
    Astc10x6Unorm,
    Astc10x6Srgb,
    Astc10x8Unorm,
    Astc10x8Srgb,
    Astc10x10Unorm,
    Astc10x10Srgb,
    Astc12x10Unorm,
    Astc12x10Srgb,
    Astc12x12Unorm,
    Astc12x12Srgb,
    Etc2RgbUnorm,
    Etc2RgbSrgb,
    Etc2RgbA1Unorm,
    Etc2RgbA1Srgb,
    Etc2RgbaUnorm,
    Etc2RgbaSrgb,
    EacR11Unorm,
    EacR11Snorm,
    EacRg11Unorm,
    EacRg11Snorm
};

struct FormatBlock {
    u32 width;
    u32 height;
    u32 bytes;
    bool operator==(const FormatBlock&) const = default;
};

constexpr std::optional<FormatBlock> BlockFor(Format format) {
    using enum Format;
    switch (format) {
    case Undefined:
        return std::nullopt;
    case R8Unorm:
        return FormatBlock{1, 1, 1};
    case Rg8Unorm:
    case D16Unorm:
        return FormatBlock{1, 1, 2};
    case Rgba8Unorm:
    case Rgba8Srgb:
    case Bgra8Unorm:
    case Bgra8Srgb:
    case R32Uint:
    case R32Sint:
    case R32Float:
    case Rgba8Snorm:
    case Rgba8Uint:
    case Rgba8Sint:
    case D24UnormS8Uint:
    case D32Float:
        return FormatBlock{1, 1, 4};
    case Rg32Float:
    case Rgba16Float:
    case Rgba16Uint:
    case Rgba16Sint:
    case D32FloatS8Uint:
        return FormatBlock{1, 1, 8};
    case Rgb32Float:
        return FormatBlock{1, 1, 12};
    case Rgba32Float:
    case Rgba32Uint:
    case Rgba32Sint:
        return FormatBlock{1, 1, 16};
    case Bc1RgbUnorm:
    case Bc1RgbSrgb:
    case Bc1RgbaUnorm:
    case Bc1RgbaSrgb:
    case Bc4Unorm:
    case Bc4Snorm:
    case Etc2RgbUnorm:
    case Etc2RgbSrgb:
    case Etc2RgbA1Unorm:
    case Etc2RgbA1Srgb:
    case EacR11Unorm:
    case EacR11Snorm:
        return FormatBlock{4, 4, 8};
    case Bc2Unorm:
    case Bc2Srgb:
    case Bc3Unorm:
    case Bc3Srgb:
    case Bc5Unorm:
    case Bc5Snorm:
    case Bc6hUfloat:
    case Bc6hSfloat:
    case Bc7Unorm:
    case Bc7Srgb:
    case Etc2RgbaUnorm:
    case Etc2RgbaSrgb:
    case EacRg11Unorm:
    case EacRg11Snorm:
    case Astc4x4Unorm:
    case Astc4x4Srgb:
        return FormatBlock{4, 4, 16};
    case Astc5x4Unorm:
    case Astc5x4Srgb:
        return FormatBlock{5, 4, 16};
    case Astc5x5Unorm:
    case Astc5x5Srgb:
        return FormatBlock{5, 5, 16};
    case Astc6x5Unorm:
    case Astc6x5Srgb:
        return FormatBlock{6, 5, 16};
    case Astc6x6Unorm:
    case Astc6x6Srgb:
        return FormatBlock{6, 6, 16};
    case Astc8x5Unorm:
    case Astc8x5Srgb:
        return FormatBlock{8, 5, 16};
    case Astc8x6Unorm:
    case Astc8x6Srgb:
        return FormatBlock{8, 6, 16};
    case Astc8x8Unorm:
    case Astc8x8Srgb:
        return FormatBlock{8, 8, 16};
    case Astc10x5Unorm:
    case Astc10x5Srgb:
        return FormatBlock{10, 5, 16};
    case Astc10x6Unorm:
    case Astc10x6Srgb:
        return FormatBlock{10, 6, 16};
    case Astc10x8Unorm:
    case Astc10x8Srgb:
        return FormatBlock{10, 8, 16};
    case Astc10x10Unorm:
    case Astc10x10Srgb:
        return FormatBlock{10, 10, 16};
    case Astc12x10Unorm:
    case Astc12x10Srgb:
        return FormatBlock{12, 10, 16};
    case Astc12x12Unorm:
    case Astc12x12Srgb:
        return FormatBlock{12, 12, 16};
    }
    return std::nullopt;
}

struct Extent {
    u32 width;
    u32 height;
    u32 depth{1};
    bool operator==(const Extent&) const = default;
};

struct Rect {
    i32 x;
    i32 y;
    u32 width;
    u32 height;
};

struct Linear {
    u64 row_pitch;
    bool operator==(const Linear&) const = default;
};

enum class GobOrder : u8 { Maxwell, Ampere };

struct BlockLinear {
    u8 log2_block_height;
    u8 log2_block_depth;
    GobOrder gob_order{GobOrder::Maxwell};
    bool load_store_hint{};
    bool operator==(const BlockLinear&) const = default;
};

struct ImageView {
    BufferRange storage;
    Format format;
    Extent extent;
    std::variant<Linear, BlockLinear> layout;
    u64 layer_stride{};
    u32 base_layer{};
    u32 layers{1};
    u32 base_mip{};
    u32 levels{1};
    u32 samples{1};
    bool operator==(const ImageView&) const = default;
};

enum class SamplerFilter : u8 { Nearest, Linear };
enum class SamplerMipFilter : u8 { None, Nearest, Linear };
enum class SamplerAddress : u8 { Repeat, MirroredRepeat, ClampToEdge, ClampToBorder };

struct SamplerDescription {
    SamplerFilter min_filter{SamplerFilter::Nearest};
    SamplerFilter mag_filter{SamplerFilter::Nearest};
    SamplerMipFilter mip_filter{SamplerMipFilter::None};
    SamplerAddress address_u{SamplerAddress::Repeat};
    SamplerAddress address_v{SamplerAddress::Repeat};
    SamplerAddress address_w{SamplerAddress::Repeat};
    f32 lod_min{};
    f32 lod_max{1000};
    f32 lod_bias{};
    std::array<f32, 4> border_color{};
    bool operator==(const SamplerDescription&) const = default;
};

struct SampledImage {
    ImageView image;
    SamplerId sampler;
    std::optional<SamplerDescription> description{};
    bool operator==(const SampledImage&) const = default;
};

struct NullSampledImage {
    SamplerDescription description;
    bool operator==(const NullSampledImage&) const = default;
};

struct Binding {
    u32 set;
    u32 binding;
    u32 element;
    std::variant<BufferRange, std::span<const std::byte>, SampledImage, ImageView, SamplerId,
                 NullSampledImage>
        resource;
};

struct Program {
    ProgramKey key;
    std::span<const ShaderHash> shaders;
};

struct Bindings {
    Program program;
    std::span<const Binding> resources;
    std::span<const std::byte> push_constants{};
};

} // namespace lichii::gpu
