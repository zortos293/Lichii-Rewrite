#pragma once

#include "base/types.hpp"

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
    D32FloatS8Uint
};

struct Extent {
    u32 width;
    u32 height;
    u32 depth{1};
};

struct Rect {
    i32 x;
    i32 y;
    u32 width;
    u32 height;
};

struct Linear {
    u64 row_pitch;
};

struct BlockLinear {
    u8 log2_block_height;
    u8 log2_block_depth;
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
};

struct SampledImage {
    ImageView image;
    SamplerId sampler;
};

struct Binding {
    u32 set;
    u32 binding;
    u32 element;
    std::variant<BufferRange, std::span<const std::byte>, SampledImage, ImageView, SamplerId> resource;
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
