#pragma once

#include "gpu/nvn/replay/replay.hpp"

namespace lichii::gpu::nvn::detail {

using Lease = std::shared_ptr<const void>;
struct QueueState {
    std::map<Slot, Pinned<std::variant<BufferRange, SampledImage>>> slots;
    std::optional<Pinned<ImageView>> color;
    std::optional<Viewport> viewport;
};

struct Rendering {
    std::optional<ImageView> depth;
    std::optional<ColorTarget> color;
    std::optional<Viewport> viewport;
};

struct Draw {
    DrawCall call;
    std::optional<IndexBuffer> indices;
    std::vector<Binding> bindings;
    Rendering state;
};

struct Clear {
    ClearCall call;
    Rendering state;
};

struct Dispatch {
    Workgroups groups;
    std::vector<Binding> bindings;
};

struct Copy {
    std::variant<BufferRange, ImageRegion> source;
    BufferRange destination;
};

struct Shaders {
    ProgramKey key{};
    std::vector<ShaderHash> hashes;
    std::vector<std::byte> push_constants;
    std::vector<std::size_t> writes;
};

struct Batch {
    Submission submission;
    std::vector<Submission> waits;
    Shaders graphics, compute;
    std::vector<std::variant<Draw, Dispatch, Clear, Copy, BarrierKind>> commands;
    std::vector<Lease> leases;
};

[[nodiscard]] std::expected<Batch, ReplayError> Prepare(Submission submission, const Recorder& recorder,
                                                        std::span<const Handle> handles, const Inputs& inputs,
                                                        Resources& resources, QueueState& queue);

} // namespace lichii::gpu::nvn::detail
