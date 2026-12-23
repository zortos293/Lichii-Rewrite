#pragma once

#include "base/types.hpp"

#include <array>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace lichii::gpu::shader {

enum class GuestIsa : u8 { Maxwell, Ampere };
enum class Stage : u8 { Vertex, TessControl, TessEvaluation, Geometry, Fragment, Compute, Task, Mesh };
enum class FlushMode : u8 { Emulate, ExecutionMode, Native };
enum class Lanes : u8 { Scalar, Quad, Warp32 };

struct HostCaps {
    Lanes lanes{};
    FlushMode flush{};
    bool preserve_float32{}, preserve_float64{};
    bool float16{}, float64{};
    bool quad{}, draw_parameters{}, output_layer{}, geometry{}, tessellation{};
    bool storage_read_without_format{}, storage_write_without_format{};
    u32 uniform_buffers{18};
    u32 max_feedback_stride{};
    bool operator==(const HostCaps&) const = default;
};

enum class StorageFormat : u8 {
    Unknown,
    Rgba32Float,
    Rgba16Float,
    R32Float,
    Rgba8Unorm,
    Rgba8Snorm,
    Rgba32Sint,
    Rgba16Sint,
    Rgba8Sint,
    R32Sint,
    Rgba32Uint,
    Rgba16Uint,
    Rgba8Uint,
    R32Uint
};

struct FeedbackLayout {
    u32 stride;
    std::vector<u8> slots;
    bool operator==(const FeedbackLayout&) const = default;
};

enum class ViewportAxis : u8 {
    PositiveX,
    NegativeX,
    PositiveY,
    NegativeY,
    PositiveZ,
    NegativeZ,
    PositiveW,
    NegativeW
};
using ViewportSwizzle = std::array<ViewportAxis, 4>;
inline constexpr ViewportSwizzle kIdentitySwizzle{ViewportAxis::PositiveX, ViewportAxis::PositiveY,
                                                  ViewportAxis::PositiveZ, ViewportAxis::PositiveW};

enum class TessDomain : u8 { Isolines, Triangles, Quads };
enum class TessSpacing : u8 { Equal, FractionalOdd, FractionalEven };
enum class TessOutput : u8 { Points, Lines, Clockwise, CounterClockwise };

struct Tessellation {
    TessDomain domain;
    TessSpacing spacing;
    TessOutput output;
    bool operator==(const Tessellation&) const = default;
};

struct PipelineFacts {
    std::array<u32, 3> local_size{1, 1, 1};
    u32 shared_bytes{};
    u32 code_address{};
    u32 integer_attributes{}, signed_attributes{};
    u32 integer_targets{}, signed_targets{};
    u64 integer_textures{}, signed_textures{};
    u32 clip_mask{};
    std::array<StorageFormat, 8> storage_formats{};
    std::optional<FeedbackLayout> feedback{};
    ViewportSwizzle viewport_swizzle = kIdentitySwizzle;
    std::optional<Tessellation> tessellation{};
    bool last_pre_raster{true};
    bool operator==(const PipelineFacts&) const = default;
};

using ConstantReader = std::function<std::optional<u32>(u32 bank, u32 byte_offset)>;

struct TranslateRequest {
    GuestIsa isa;
    Stage stage;
    std::span<const std::byte> code;
    std::span<const u32> header{};
    PipelineFacts facts{};
    HostCaps caps{};
    ConstantReader read_constant{};
};

struct UniformBuffer {
    u32 bank;
    u32 bytes;
    bool storage_descriptor;
};

struct ConstantLocation {
    u32 bank;
    u32 byte_offset;
};

struct StorageBuffer {
    ConstantLocation address;
    bool read, written;
    std::optional<u32> indirect_byte_offset;
    std::optional<u32> table_window;
    bool table_in_storage;
};

struct Texture {
    ConstantLocation handle;
    u8 dimension;
    bool bindless, array, shadow, multisample;
    std::variant<std::monostate, ConstantLocation, u32> sampler;
    u32 count, stride;
};

struct StorageImage {
    u32 slot;
    ConstantLocation handle;
    u8 dimension;
    bool bindless;
    StorageFormat format;
};

enum class Auxiliary : u8 {
    RootTable,
    ResolutionScale,
    BufferBases,
    ImageFormats,
    PageMap,
    WriteLog,
    DrawParameters,
    TaskPayload
};

struct Resource {
    u32 set;
    u32 binding;
    std::variant<UniformBuffer, StorageBuffer, Texture, StorageImage, Auxiliary> source;
};

using ResourceLayout = std::vector<Resource>;

struct Translated {
    std::vector<u32> spirv;
    ResourceLayout resources;
};

struct Refusal {
    std::string instruction;
    u32 offset;
    std::string reason;
};

[[nodiscard]] std::expected<Translated, Refusal> Translate(const TranslateRequest& request);

} // namespace lichii::gpu::shader
