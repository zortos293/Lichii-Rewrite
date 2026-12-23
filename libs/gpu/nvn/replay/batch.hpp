#pragma once

#include "gpu/nvn/replay/replay.hpp"

namespace lichii::gpu::nvn::detail {

using Lease = std::shared_ptr<const void>;
struct QueueState {
    std::map<Slot, std::variant<Pinned<BufferRange>, BindBuffer, BindTexture>> slots;
    std::optional<SetDescriptorPool> textures, samplers;
    std::optional<Pinned<ImageView>> color;
    std::optional<Viewport> viewport;
    u32 row_stride{};
};

struct Rendering {
    std::optional<ImageView> depth;
    std::optional<ColorTarget> color;
    std::optional<Viewport> viewport;
    Lease depth_owner, color_owner;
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

struct Batch {
    Submission submission;
    std::vector<Submission> waits;
    std::shared_ptr<Programs> programs;
    std::vector<std::variant<Draw, Dispatch, Clear, CopyCall, BarrierKind>> commands;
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
