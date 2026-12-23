#pragma once

#include "gpu/nvn/replay/replay.hpp"

namespace lichii::gpu::nvn::detail {

using Lease = std::shared_ptr<const void>;
using Slots = std::map<Slot, Pinned<std::variant<BufferRange, SampledImage>>>;

struct Draw {
    DrawCall call;
    std::optional<IndexBuffer> indices;
    std::vector<Binding> bindings;
};

struct Dispatch {
    Workgroups groups;
    std::vector<Binding> bindings;
};

struct Upload {
    BufferRange source, destination;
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
    std::optional<ImageView> depth;
    std::optional<ColorTarget> color;
    std::optional<Viewport> viewport;
    std::vector<std::variant<Draw, Dispatch, gpu::ClearDepthStencil, Upload, BarrierKind>> commands;
    std::vector<Lease> leases;
};

[[nodiscard]] std::expected<Batch, ReplayError> Prepare(Submission submission, const Recorder& recorder,
                                                        std::span<const Handle> handles, const Inputs& inputs,
                                                        Resources& resources, Slots& slots);

} // namespace lichii::gpu::nvn::detail
