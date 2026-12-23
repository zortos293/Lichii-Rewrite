#pragma once

#include "gpu/draw_state/resources.hpp"

#include <array>
#include <optional>

namespace lichii::gpu {

enum class Topology : u8 {
    Points,
    Lines,
    LineStrip,
    LineLoop,
    Triangles,
    TriangleStrip,
    TriangleFan,
    Quads,
    QuadStrip,
    Polygon,
    LinesAdjacency,
    LineStripAdjacency,
    TrianglesAdjacency,
    TriangleStripAdjacency,
    Patches
};
enum class IndexType : u8 { U8, U16, U32 };
enum class Cull : u8 { None, Front, Back, Both };
enum class PolygonMode : u8 { Fill, Line, Point };
enum class ProvokingVertex : u8 { First, Last, PreferLast };
enum class Dilation : u8 { None, QuarterPixel, HalfPixel, ThreeQuarterPixel };
enum class Compare : u8 { Never, Less, Equal, LessEqual, Greater, NotEqual, GreaterEqual, Always };
enum class StencilOp : u8 {
    Keep,
    Zero,
    Replace,
    IncrementClamp,
    DecrementClamp,
    Invert,
    IncrementWrap,
    DecrementWrap
};
enum class BlendOp : u8 { Add, Subtract, ReverseSubtract, Min, Max };
enum class BlendFactor : u8 {
    Zero,
    One,
    SrcColor,
    InvSrcColor,
    DstColor,
    InvDstColor,
    SrcAlpha,
    InvSrcAlpha,
    DstAlpha,
    InvDstAlpha,
    ConstantColor,
    InvConstantColor,
    ConstantAlpha,
    InvConstantAlpha,
    SrcAlphaSaturate,
    Src1Color,
    InvSrc1Color,
    Src1Alpha,
    InvSrc1Alpha
};

struct BlendEquation {
    BlendFactor source{BlendFactor::One};
    BlendFactor destination{BlendFactor::Zero};
    BlendOp op{BlendOp::Add};
};

struct ColorTarget {
    ImageView image;
    u8 write_mask{0xf};
    bool blend{};
    BlendEquation color{};
    BlendEquation alpha{};
};

struct StencilFace {
    Compare compare{Compare::Always};
    StencilOp fail{}, depth_fail{}, pass{};
    u32 reference{};
    u32 compare_mask{~0u}, write_mask{~0u};
};

struct DepthStencil {
    std::optional<Compare> depth_test;
    bool depth_write{};
    std::optional<std::array<f32, 2>> depth_bounds;
    bool stencil_test{};
    StencilFace front, back;
};

struct SubpixelBias {
    u8 x{}, y{};
    bool operator==(const SubpixelBias&) const = default;
};

struct Raster {
    PolygonMode polygon{};
    Cull cull{};
    bool clockwise{}, discard{}, depth_clamp{}, conservative{}, alpha_to_coverage{};
    f32 line_width{1}, point_size{1};
    f32 depth_bias{}, slope_factor{}, bias_clamp{};
    u32 sample_mask{~0u};
    u32 patch_vertices{};
    ProvokingVertex provoking_vertex{ProvokingVertex::First};
    Dilation dilation{};
    SubpixelBias subpixel_bias{};
};

struct Viewport {
    f32 x, y, width, height;
    f32 min_depth{}, max_depth{1};
    std::optional<Rect> scissor;
};

struct VertexStream {
    u32 slot;
    BufferRange buffer;
    u32 stride;
    std::optional<u32> instance_divisor;
};

struct Attribute {
    u32 location;
    u32 stream;
    u32 offset;
    Format format;
};

struct IndexBuffer {
    BufferRange buffer;
    IndexType type;
    std::optional<u32> restart;
};

struct FeedbackTarget {
    BufferRange output;
    BufferRange counter;
};

struct DrawState {
    Submission submission;
    Bindings bindings{};
    std::span<const VertexStream> streams{};
    std::span<const Attribute> attributes{};
    std::optional<IndexBuffer> indices{};
    std::span<const std::optional<ColorTarget>> colors{};
    std::optional<ImageView> depth{};
    std::span<const Viewport> viewports{};
    Raster raster{};
    DepthStencil depth_stencil{};
    std::array<f32, 4> blend_constant{};
    std::optional<FeedbackTarget> feedback{};
    Compare alpha_test{Compare::Always};
    f32 alpha_reference{};
    u32 patch_control_points{};
};

struct Direct {
    u32 count;
    u32 first{};
    u32 instances{1};
    u32 first_instance{};
    i32 base_vertex{};
};

struct Indirect {
    BufferRange commands;
    u32 max_count;
    u32 stride;
    std::optional<BufferRange> count;
};

struct Workgroups {
    u32 x, y, z;
};

struct DrawCall {
    Topology topology;
    std::variant<Direct, Indirect, Workgroups> arguments;
};

struct DispatchState {
    Submission submission;
    Bindings bindings;
    std::variant<Workgroups, BufferRange> groups;
};

struct ClearColor {
    u32 target;
    std::variant<std::array<f32, 4>, std::array<i32, 4>, std::array<u32, 4>> value;
    u8 mask{0xf};
};

struct ClearDepthStencil {
    std::optional<f32> depth;
    std::optional<u32> stencil;
    u32 stencil_mask{~0u};
};

struct ClearCall {
    std::variant<ClearColor, ClearDepthStencil> value;
    std::optional<Rect> region{};
};

struct ImageRegion {
    ImageView image;
    Rect region;
    u32 z{};
};

struct CopyCall {
    Submission submission;
    std::variant<BufferRange, ImageRegion> source, destination;
    bool linear_filter{};
    u64 buffer_row_stride{};
    bool mirror_x{}, mirror_y{};
};

enum class ColorSpace : u8 { Srgb, Linear, Hdr10, ScRgb };

struct PresentCall {
    Submission submission;
    DisplayId display;
    ImageView image;
    Rect crop;
    ColorSpace color_space{ColorSpace::Srgb};
    u32 interval{1};
};

} // namespace lichii::gpu
