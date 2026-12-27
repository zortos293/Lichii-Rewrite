#pragma once

#include "gpu/nvn/replay/replay.hpp"

namespace lichii::gpu::nvn::detail {

using Lease = std::shared_ptr<const void>;

struct FeedbackSession {
    Pinned<BufferRange> counters;
    u32 stride;
    bool paused{};
};

struct PatchState {
    u32 points{};
    std::array<f32, 2> inner{1, 1};
    std::array<f32, 4> outer{1, 1, 1, 1};
};

struct FragmentState {
    Compare alpha_test{Compare::Always};
    f32 alpha_reference{};
    std::array<f32, 4> blend_constant{};
};

struct StencilValues {
    u8 compare_mask{0xff}, write_mask{0xff}, reference{};

    void Apply(StencilFace& face) const {
        face.compare_mask = compare_mask;
        face.write_mask = write_mask;
        face.reference = reference;
    }
};

struct QueueState {
    bool initial_upper_left{};
    std::map<Slot, std::variant<Pinned<BufferRange>, BindBuffer, BindTexture>> slots;
    std::optional<SetDescriptorPool> textures, samplers;
    shader::ViewportSwizzle viewport_swizzle = shader::kIdentitySwizzle;
    std::optional<GraphicsStages> stages;
    PatchState patch;
    u32 feedback_stride{};
    VertexRange feedback_output{};
    std::optional<FeedbackSession> feedback;
    std::optional<SetRenderTargets> targets;
    std::optional<Viewport> viewport;
    u32 row_stride{}, image_stride{};
    std::optional<BindBlend> equations;
    std::optional<bool> blend;
    FragmentState fragment;
    std::optional<u8> write_mask;
    BindCoverage coverage;
    BindMultisample multisample{};
    std::optional<Pinned<BufferRange>> scratch;
    Raster raster{.provoking_vertex = ProvokingVertex::PreferLast};
    bool offset_enabled{};
    SetPolygonOffsetClamp offset{};
    StencilValues front, back;
    DepthStencil depth_stencil{};
    std::optional<std::array<f32, 2>> depth_bounds;
    std::vector<Attribute> attributes;
    std::vector<StreamLayout> streams;
    std::optional<u32> restart;
    std::array<std::variant<std::monostate, VertexRange, Pinned<BufferRange>>, 16> vertex_buffers;
};

struct Rendering {
    std::optional<ImageView> depth;
    std::optional<ColorTarget> color;
    std::optional<Viewport> viewport;
    Lease depth_owner, color_owner;
};

struct GraphicsSelection {
    GraphicsShaders shaders;
    bool near_zero;
    ProgramKey key{};
    PatchState patch{};
};

struct Draw {
    DrawCall call;
    std::optional<IndexBuffer> indices;
    std::vector<Binding> bindings;
    Rendering state;
    Raster raster{};
    DepthStencil depth_stencil{};
    std::vector<Attribute> attributes{};
    std::vector<VertexStream> streams{};
    std::optional<GraphicsSelection> graphics{};
    std::optional<FeedbackTarget> feedback{};
    std::optional<ReportTarget> byte_count{};
    FragmentState fragment{};
};

struct Clear {
    ClearCall call;
    Rendering state;
};

struct TextureDraw {
    CopyCall blit;
};

struct CompareReports {
    struct Count {
        BufferRange range;
        ReportTarget target;
    };
    std::array<Count, 2> counts;
    bool equal;
};

struct Dispatch {
    Workgroups groups;
    std::vector<Binding> bindings;
};

struct Shaders {
    ProgramKey key{};
    std::vector<ShaderHash> hashes;
    std::vector<std::byte> push_constants;
    std::vector<std::size_t> writes;
};

struct Programs {
    Shaders graphics, compute;
};

struct EventWait {
    EventWord word;
    u32 value;
    bool greater_equal_wrap;
};

struct EventSignal {
    EventWord word;
    u32 value;
    bool add;
};

struct WriteReport {
    BufferRange range;
    ReportTarget target;
    std::variant<Counter, u32> source;
};

struct ZCull {
    static constexpr u32 kTile = 32;
    static constexpr u64 kPairBytes = 2 * sizeof(f32);
    static constexpr u64 Tiles(u32 extent) { return (u64{extent} + kTile - 1) / kTile; }
    static constexpr u64 Payload(Extent extent) {
        return kPairBytes * Tiles(extent.width) * Tiles(extent.height);
    }

    ZCullTransfer::Operation operation;
    ImageView depth;
    BufferRange buffer;
    ReportTarget pixels, bounds;
};

struct Batch {
    Submission submission;
    std::vector<Submission> waits;
    std::shared_ptr<Programs> programs;
    std::vector<std::variant<Draw, Dispatch, Clear, TextureDraw, CopyCall, BarrierKind, ResetSamples,
                             WriteReport, SetRenderEnable, CompareReports, ZCull>>
        commands;
    std::vector<Lease> leases;
    std::optional<EventWait> event_wait;
    std::optional<EventSignal> event_signal;
    bool fenced{};
};

struct Plan {
    std::vector<Batch> batches;
    std::map<Sync*, Submission> fences;
};

[[nodiscard]] std::expected<Plan, ReplayError> Prepare(Submission submission, const Recorder& recorder,
                                                       std::span<const Handle> handles, const Inputs& inputs,
                                                       Resources& resources, QueueState& queue);

} // namespace lichii::gpu::nvn::detail
