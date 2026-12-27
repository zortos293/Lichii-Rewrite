// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// NVN enum values: Copyright (c) 2020 h1k421 (MIT)
#include "gpu/nvn/replay/batch.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

#include "base/unimplemented.hpp"
#include "gpu/image/layout.hpp"

namespace lichii::gpu::nvn::detail {
namespace {

using enum ReplayError;
using Status = std::expected<void, ReplayError>;
constexpr std::array kTopologies{Topology::Points,
                                 Topology::Lines,
                                 Topology::LineLoop,
                                 Topology::LineStrip,
                                 Topology::Triangles,
                                 Topology::TriangleStrip,
                                 Topology::TriangleFan,
                                 Topology::Quads,
                                 Topology::QuadStrip,
                                 Topology::Polygon,
                                 Topology::LinesAdjacency,
                                 Topology::LineStripAdjacency,
                                 Topology::TrianglesAdjacency,
                                 Topology::TriangleStripAdjacency,
                                 Topology::Patches};
constexpr std::array kIndices{IndexType::U8, IndexType::U16, IndexType::U32};
constexpr i32 kCompute = 5;
constexpr u64 kTextureMask = 0xfffff;

bool TextureOnly(u64 handle) {
    return (handle & ~kTextureMask) == (u64{1} << 32);
}

bool Valid(const Pinned<BufferRange>& buffer, u64 size) {
    return buffer.owner && buffer.value.size == size &&
           buffer.value.offset <= std::numeric_limits<u64>::max() - size;
}

bool FloatInput(Format format) {
    using enum Format;
    return format == R8Unorm || format == Rg8Unorm || format == Rgba8Unorm || format == Rgba8Snorm ||
           format == R32Float || format == Rg32Float || format == Rgb32Float || format == Rgba32Float ||
           format == Rgba16Float;
}

void SetBounds(std::optional<Viewport>& viewport, const SetViewport& bounds) {
    if (!viewport) {
        viewport.emplace();
    }
    viewport->x = bounds.x;
    viewport->y = bounds.y;
    viewport->width = bounds.width;
    viewport->height = bounds.height;
}

void SetClip(std::optional<Viewport>& viewport, Rect rect) {
    if (!viewport) {
        viewport.emplace();
    }
    viewport->scissor = rect;
}

void SetTargets(Rendering& state, const SetRenderTargets& targets) {
    state.color = ColorTarget{targets.color.value};
    state.color_owner = targets.color.owner;
    if (targets.depth) {
        state.depth = targets.depth->value;
        state.depth_owner = targets.depth->owner;
    } else {
        state.depth.reset();
        state.depth_owner.reset();
    }
}

Status UnsupportedTextureDraw() {
    Unimplemented("nvnCommandBufferDrawTexture");
    return std::unexpected(InvalidCommand);
}

std::optional<Rect> BlitBounds(const std::array<f32, 4>& corners, const ImageView& image) {
    if (image.format != Format::Rgba8Unorm || image.extent.depth != 1 || image.samples != 1 ||
        image.layers != 1 || image.levels != 1 || image.base_layer || image.base_mip) {
        return {};
    }
    for (const auto value : corners) {
        if (!(value >= 0 && value <= static_cast<f64>(std::numeric_limits<i32>::max())) ||
            value != std::trunc(value)) {
            return {};
        }
    }
    const auto [x0, y0, x1, y1] = corners;
    const auto [left, right] = std::minmax({static_cast<u32>(x0), static_cast<u32>(x1)});
    const auto [top, bottom] = std::minmax({static_cast<u32>(y0), static_cast<u32>(y1)});
    if (right > image.extent.width || bottom > image.extent.height) {
        return {};
    }
    return Rect{static_cast<i32>(left), static_cast<i32>(top), right - left, bottom - top};
}

struct Builder {
    const Inputs& inputs;
    Resources& resources;
    QueueState& queue;
    const Recorder& recorder;
    Rendering state{};
    Plan plan{};
    Batch batch{};
    SnapshotBudget budget{1 << 18, 64 << 20};

    std::expected<Pinned<BufferRange>, ReplayError> Buffer(u64 address, u64 size) {
        if (!size || address > std::numeric_limits<u64>::max() - size) {
            return std::unexpected(InvalidMemory);
        }
        auto buffer = resources.Buffer(address, size);
        if (!buffer || !Valid(*buffer, size)) {
            return std::unexpected(MissingResource);
        }
        batch.leases.push_back(buffer->owner);
        return *buffer;
    }

    template <class T>
    Status Emit(T command) {
        if (queue.scratch) {
            batch.leases.push_back(queue.scratch->owner);
        }
        constexpr bool compute = std::is_same_v<T, Dispatch>;
        if constexpr (!compute) {
            if (queue.stages) {
                auto vertex = (*queue.stages)[0];
                const auto fragment = (*queue.stages)[1];
                auto evaluation = (*queue.stages)[kEvaluationStage];
                if (!vertex || !fragment || !inputs.register_graphics || !state.color ||
                    state.color->image.format != Format::Rgba8Unorm ||
                    (state.depth && state.depth->format != Format::D32Float &&
                     state.depth->format != Format::D24UnormS8Uint) ||
                    !state.viewport) {
                    return std::unexpected(MissingResource);
                }
                if (inputs.upper_left) {
                    auto& viewport = *command.state.viewport;
                    viewport.y += viewport.height;
                    viewport.height = -viewport.height;
                }
                if (!inputs.graphics_layout) {
                    return std::unexpected(MissingResource);
                }
                if (evaluation) {
                    if (!inputs.specialize_pre_raster) {
                        return std::unexpected(MissingResource);
                    }
                    vertex = inputs.specialize_pre_raster(*vertex, shader::kIdentitySwizzle, false);
                    if (!vertex) {
                        return std::unexpected(MissingResource);
                    }
                }
                if (queue.viewport_swizzle != shader::kIdentitySwizzle) {
                    if (!inputs.specialize_pre_raster) {
                        return std::unexpected(MissingResource);
                    }
                    auto& selected = evaluation ? evaluation : vertex;
                    selected = inputs.specialize_pre_raster(*selected, queue.viewport_swizzle, true);
                    if (!selected) {
                        return std::unexpected(MissingResource);
                    }
                }
                if (evaluation) {
                    command.graphics = GraphicsSelection{
                        std::array{*vertex, *evaluation, *fragment}, inputs.near_zero, {}, queue.patch};
                } else {
                    command.graphics = GraphicsSelection{GraphicsPair{*vertex, *fragment}, inputs.near_zero};
                }
                for (auto hash : Hashes(command.graphics->shaders)) {
                    if (auto status = Bind(inputs.graphics_layout(hash), false, command.bindings); !status) {
                        return status;
                    }
                }
                batch.commands.emplace_back(std::move(command));
                return {};
            }
            if (queue.viewport_swizzle != shader::kIdentitySwizzle) {
                return std::unexpected(MissingResource);
            }
        }
        auto& bindings = command.bindings;
        const auto& pipeline = compute ? inputs.compute : inputs.graphics;
        if (!pipeline) {
            return std::unexpected(MissingResource);
        }
        if (auto status = Bind(pipeline->descriptors, compute, bindings); !status) {
            return status;
        }
        batch.commands.emplace_back(std::move(command));
        return {};
    }

    Status Handles(const Descriptor& descriptor, std::vector<Binding>& bindings) {
        if (!descriptor.bytes || descriptor.bytes > kHandleBytes || descriptor.written) {
            return std::unexpected(InvalidCommand);
        }
        if (!budget.Charge(0, descriptor.bytes)) {
            return std::unexpected(LimitExceeded);
        }
        auto table = std::make_shared<std::vector<std::byte>>(descriptor.bytes);
        const auto store = [&](u32 offset, auto value) {
            const auto count = std::min<std::size_t>(sizeof(value), descriptor.bytes - offset);
            std::memcpy(table->data() + offset, &value, count);
        };
        for (u32 i = 0; i * sizeof(u32) < std::min(kHandleOffset, descriptor.bytes); ++i) {
            store(i * sizeof(u32), i);
        }
        for (u32 offset = kHandleOffset; offset < descriptor.bytes; offset += sizeof(u64)) {
            const auto slot = static_cast<i32>((offset - kHandleOffset) / sizeof(u64));
            const auto it = queue.slots.find({ResourceKind::Texture, descriptor.slot.stage, slot});
            if (it != queue.slots.end()) {
                store(offset, std::get<BindTexture>(it->second).handle);
            }
        }
        bindings.push_back(
            {descriptor.set, descriptor.binding, descriptor.element, std::span<const std::byte>{*table}});
        batch.leases.push_back(std::move(table));
        return {};
    }

    std::optional<Pinned<SampledImage>> Sample(const Descriptor& descriptor, u64 handle) {
        if (descriptor.sampler_slot) {
            const auto it =
                queue.slots.find({ResourceKind::Texture, descriptor.slot.stage, *descriptor.sampler_slot});
            if (!TextureOnly(handle) || it == queue.slots.end()) {
                return {};
            }
            const auto sampler = std::get<BindTexture>(it->second).handle;
            if ((sampler & kTextureMask) || sampler >> 32) {
                return {};
            }
            handle = (handle & kTextureMask) | sampler;
        } else if (TextureOnly(handle) && queue.stages) {
            handle &= kTextureMask;
        }
        return resources.Texture(handle, Pools());
    }

    Status Bind(std::span<const Descriptor> descriptors, bool compute, std::vector<Binding>& bindings) {
        if (!budget.Charge(descriptors.size(), 0)) {
            return std::unexpected(LimitExceeded);
        }
        bindings.reserve(bindings.size() + descriptors.size());
        for (const auto& descriptor : descriptors) {
            if (descriptor.slot.kind == ResourceKind::ResolutionScale) {
                if (compute || !queue.stages || descriptor.slot.stage != 1 || descriptor.written) {
                    return std::unexpected(InvalidCommand);
                }
                bindings.push_back({descriptor.set, descriptor.binding, descriptor.element,
                                    std::as_bytes(std::span{kNativeResolutionScale})});
                continue;
            }
            if (!compute && descriptor.slot.kind == ResourceKind::DriverHandles) {
                if (auto status = Handles(descriptor, bindings); !status) {
                    return status;
                }
                continue;
            }
            const auto it = queue.slots.find(descriptor.slot);
            if ((descriptor.slot.stage == kCompute) != compute ||
                (descriptor.written && descriptor.slot.kind != ResourceKind::Storage)) {
                return std::unexpected(MissingResource);
            }
            if (it == queue.slots.end()) {
                if (!compute && queue.stages && descriptor.slot.kind == ResourceKind::Texture &&
                    !descriptor.sampler_slot) {
                    if (auto empty = resources.UnboundTexture(Pools())) {
                        bindings.push_back({descriptor.set, descriptor.binding, descriptor.element, *empty});
                        continue;
                    }
                }
                return std::unexpected(MissingResource);
            }
            if (const auto* bind = std::get_if<BindBuffer>(&it->second)) {
                if (bind->size < descriptor.bytes) {
                    return std::unexpected(MissingResource);
                }
                const auto range = Buffer(bind->address, bind->size);
                if (!range) {
                    return std::unexpected(range.error());
                }
                bindings.push_back({descriptor.set, descriptor.binding, descriptor.element, range->value});
                continue;
            }
            if (const auto* bind = std::get_if<BindTexture>(&it->second)) {
                auto texture = Sample(descriptor, bind->handle);
                if (!texture || !texture->owner) {
                    return std::unexpected(MissingResource);
                }
                batch.leases.push_back(std::move(texture->owner));
                bindings.push_back({descriptor.set, descriptor.binding, descriptor.element, texture->value});
                continue;
            }
            const auto& pin = std::get<Pinned<BufferRange>>(it->second);
            if (pin.value.size < descriptor.bytes) {
                return std::unexpected(MissingResource);
            }
            batch.leases.push_back(pin.owner);
            bindings.push_back({descriptor.set, descriptor.binding, descriptor.element, pin.value});
        }
        return {};
    }

    Status Record(const SetPatchSize& size) {
        queue.patch.points = size.points;
        return {};
    }

    Status Record(const SetInnerLevels& levels) {
        queue.patch.inner = levels.values;
        return {};
    }

    Status Record(const SetOuterLevels& levels) {
        queue.patch.outer = levels.values;
        return {};
    }

    Status Record(const SetViewportSwizzle& swizzle) {
        queue.viewport_swizzle = swizzle.axes;
        return {};
    }

    Status Record(const BindProgram& bind) {
        if (bind.mask & 1) {
            queue.feedback_stride = bind.feedback_stride;
        }
        if (!queue.stages) {
            queue.stages.emplace();
        }
        for (std::size_t i = 0; i < bind.stages.size(); ++i) {
            if (bind.mask & (1u << i)) {
                (*queue.stages)[i] = bind.stages[i];
            }
        }
        return {};
    }

    Status Record(const BindBuffer& bind) {
        if (bind.stage < 0 || bind.stage > kCompute || bind.index < 0 || bind.index >= 16) {
            return std::unexpected(InvalidCommand);
        }
        const Slot slot{bind.storage ? ResourceKind::Storage : ResourceKind::Uniform, bind.stage, bind.index};
        if (!bind.size) {
            queue.slots.erase(slot);
            return {};
        }
        auto range = Buffer(bind.address, bind.size);
        if (!range) {
            return std::unexpected(range.error());
        }
        if (resources.IsVirtual(bind.address, bind.size)) {
            queue.slots[slot] = bind;
        } else {
            queue.slots[slot] = std::move(*range);
        }
        return {};
    }

    std::optional<DescriptorRange> Pool(const SetDescriptorPool& selection) const {
        auto range = recorder.FindDescriptors(selection.kind, selection.address);
        return range && range->serial == selection.serial ? range : std::nullopt;
    }

    Status Record(const SetDescriptorPool& selection) {
        if (!Pool(selection)) {
            return std::unexpected(MissingResource);
        }
        auto& current = selection.kind == DescriptorKind::Texture ? queue.textures : queue.samplers;
        current = selection;
        return {};
    }

    DescriptorPools Pools() const {
        return {queue.textures ? Pool(*queue.textures) : std::nullopt,
                queue.samplers ? Pool(*queue.samplers) : std::nullopt};
    }

    Status Record(const BindTexture& bind) {
        if (bind.stage < 0 || bind.stage > kCompute || bind.slot < 0 || bind.slot >= 32) {
            return std::unexpected(InvalidCommand);
        }
        if (!resources.ValidTextureHandle(bind.handle) &&
            (bind.stage == kCompute || !TextureOnly(bind.handle))) {
            return std::unexpected(MissingResource);
        }
        queue.slots[{ResourceKind::Texture, bind.stage, bind.slot}] = bind;
        return {};
    }

    Status Record(const BindTextures& bind) {
        if (!budget.Charge(bind.handles.size(), 0)) {
            return std::unexpected(LimitExceeded);
        }
        auto slot = bind.first;
        for (const auto handle : bind.handles) {
            if (auto result = Record(BindTexture{bind.stage, slot++, handle}); !result) {
                return result;
            }
        }
        return {};
    }

    Status Record(const DeferredBindings& bind) {
        const auto stride = bind.textures ? sizeof(u64) : sizeof(VertexRange);
        if (!budget.Charge(bind.source.size / stride, bind.source.size)) {
            return std::unexpected(LimitExceeded);
        }
        const auto bytes = recorder.ReadBindings(bind);
        if (bytes.size() != bind.source.size) {
            return std::unexpected(InvalidMemory);
        }
        auto slot = bind.first;
        for (std::size_t at = 0; at < bytes.size(); at += stride, ++slot) {
            if (bind.textures) {
                u64 handle;
                std::memcpy(&handle, bytes.data() + at, sizeof(handle));
                if (auto result = Record(BindTexture{bind.stage, slot, handle}); !result) {
                    return result;
                }
            } else {
                VertexRange range;
                std::memcpy(&range, bytes.data() + at, sizeof(range));
                if (auto result = Record(BindBuffer{bind.stage, slot, range.address, range.size, false});
                    !result) {
                    return result;
                }
            }
        }
        return {};
    }

    Status Record(const BindCoverage& table) {
        queue.coverage = table;
        return {};
    }

    Status Record(const SetScratch& scratch) {
        const auto base = resources.Address(scratch.pool);
        if (!base || scratch.offset > std::numeric_limits<u64>::max() - *base) {
            return std::unexpected(MissingResource);
        }
        auto pin = Buffer(*base + scratch.offset, scratch.size);
        if (!pin || pin->value.pool != scratch.pool || pin->value.offset != scratch.offset) {
            return std::unexpected(MissingResource);
        }
        queue.scratch = std::move(*pin);
        return {};
    }

    Status Upload(BufferRange destination, std::span<const std::byte> data) {
        auto source = resources.Upload(data);
        if (!source || !Valid(*source, data.size())) {
            return std::unexpected(MissingResource);
        }
        batch.leases.push_back(std::move(source->owner));
        batch.commands.emplace_back(CopyCall{batch.submission, source->value, destination});
        return {};
    }

    Status Record(const UpdateUniform& update) {
        if (update.data.empty()) {
            return {};
        }
        auto destination = Buffer(update.destination, update.data.size());
        if (!destination) {
            return std::unexpected(destination.error());
        }
        return Upload(destination->value, update.data);
    }

    Status Record(const ClearBuffer& clear) {
        if (!budget.Charge(0, clear.size)) {
            return std::unexpected(LimitExceeded);
        }
        auto destination = Buffer(clear.address, clear.size);
        if (!destination) {
            return std::unexpected(destination.error());
        }
        const std::vector<u32> words(clear.size / sizeof(u32), clear.word);
        return Upload(destination->value, std::as_bytes(std::span{words}));
    }

    Status Record(const BindBlend& bind) {
        queue.equations = bind;
        return {};
    }

    Status Record(const BindColor& bind) {
        queue.blend = bind.blend;
        queue.fragment.alpha_test = bind.alpha_test;
        return {};
    }

    Status Record(const SetAlphaRef& command) {
        queue.fragment.alpha_reference = command.reference;
        return {};
    }

    Status Record(const SetBlendColor& command) {
        queue.fragment.blend_constant = command.rgba;
        return {};
    }

    Status Record(const BindChannelMask& bind) {
        queue.write_mask = bind.mask;
        return {};
    }

    Status Record(const BindMultisample& bind) {
        queue.multisample = bind;
        queue.raster.alpha_to_coverage = bind.alpha_to_coverage;
        return {};
    }

    Status Record(SetRasterizerDiscard discard) {
        queue.raster.discard = discard.enabled;
        return {};
    }

    Status Record(SetDepthClamp clamp) {
        queue.raster.depth_clamp = clamp.enabled;
        return {};
    }

    Status Record(SetProvokingVertex vertex) {
        queue.raster.provoking_vertex = vertex.mode;
        return {};
    }

    Status Record(const BindPolygon& bind) {
        queue.raster.polygon = bind.polygon;
        queue.raster.cull = bind.cull;
        queue.raster.clockwise = bind.clockwise;
        queue.offset_enabled = bind.offset;
        return {};
    }

    Status Record(const SetPolygonOffsetClamp& set) {
        queue.offset = set;
        return {};
    }

    Status Record(const SetSampleMask& set) {
        queue.raster.sample_mask = set.mask;
        return {};
    }

    Status Record(const SetStencil& set) {
        const auto update = [&](StencilValues& face) {
            switch (set.field) {
            case SetStencil::Field::CompareMask:
                face.compare_mask = set.value;
                break;
            case SetStencil::Field::WriteMask:
                face.write_mask = set.value;
                break;
            case SetStencil::Field::Reference:
                face.reference = set.value;
                break;
            }
        };
        if (set.faces & 1) {
            update(queue.front);
        }
        if (set.faces & 2) {
            update(queue.back);
        }
        return {};
    }

    Status Record(SetConservative command) {
        queue.raster.conservative = command.enabled;
        return {};
    }

    Status Record(SetDilation command) {
        queue.raster.dilation = command.dilation;
        return {};
    }

    Status Record(SetSubpixelBias command) {
        queue.raster.subpixel_bias = command.bias;
        return {};
    }

    Status Record(const SetViewportDepthRange& command) {
        for (auto* view : {&queue.viewport, &state.viewport}) {
            if (!*view) {
                view->emplace();
            }
            (*view)->min_depth = command.range[0];
            (*view)->max_depth = command.range[1];
        }
        return {};
    }

    Status Record(const SetDepthBounds& command) {
        queue.depth_bounds = command.bounds;
        return {};
    }

    Status Record(const BindDepthStencil& bind) {
        queue.depth_stencil = bind.state;
        return {};
    }

    Status Record(const SetPointSize& point) {
        queue.raster.point_size = point.size;
        return {};
    }

    Status Record(const SetLineWidth& line) {
        queue.raster.line_width = line.width;
        return {};
    }

    Status Record(const BindAttributes& bind) {
        queue.attributes = bind.attributes;
        return {};
    }

    Status Record(const BindStreams& bind) {
        queue.streams = bind.streams;
        return {};
    }

    Status Record(const BindVertexBuffers& bind) {
        auto slot = bind.first;
        for (const auto& range : bind.ranges) {
            auto& buffer = queue.vertex_buffers[slot++];
            if (!range.size) {
                buffer = std::monostate{};
            } else if (resources.IsVirtual(range.address, range.size)) {
                buffer = range;
            } else {
                auto pin = Buffer(range.address, range.size);
                if (!pin) {
                    return std::unexpected(pin.error());
                }
                buffer = std::move(*pin);
            }
        }
        return {};
    }

    Status Record(const BindFeedback& bind) {
        if (bind.range.address % 4 || bind.range.size % 4) {
            return std::unexpected(InvalidMemory);
        }
        queue.feedback_output = bind.range;
        return {};
    }

    Status Record(const FeedbackControl& control) {
        using enum FeedbackStep;
        auto& session = queue.feedback;
        if (control.address % 4 || (control.step == Begin && !control.address)) {
            return std::unexpected(InvalidMemory);
        }
        if (control.step == Begin) {
            if (session || !queue.feedback_stride) {
                return std::unexpected(InvalidCommand);
            }
            const auto target = Buffer(control.address, 4);
            if (!target) {
                return std::unexpected(target.error());
            }
            const std::array<u32, 5> initial{queue.feedback_stride};
            auto live = resources.Upload(std::as_bytes(std::span{initial}));
            if (!live || !Valid(*live, sizeof(initial))) {
                return std::unexpected(MissingResource);
            }
            batch.leases.push_back(live->owner);
            auto stride = live->value;
            stride.size = 4;
            batch.commands.emplace_back(CopyCall{batch.submission, stride, target->value});
            live->value.offset += 4;
            live->value.size = 16;
            session.emplace(std::move(*live), queue.feedback_stride);
            return {};
        }
        if (!session || (control.step == Resume && !session->paused) ||
            (control.step == Pause && session->paused)) {
            return std::unexpected(InvalidCommand);
        }
        if (control.address) {
            auto target = Buffer(control.address, 20);
            if (!target) {
                return std::unexpected(target.error());
            }
            auto guest = target->value;
            guest.offset += 4;
            guest.size = 16;
            batch.leases.push_back(session->counters.owner);
            const auto live = session->counters.value;
            if (control.step == Resume) {
                batch.commands.emplace_back(CopyCall{batch.submission, guest, live});
            } else {
                batch.commands.emplace_back(CopyCall{batch.submission, live, guest});
            }
        }
        if (control.step == End) {
            session.reset();
        } else {
            session->paused = control.step == Pause;
        }
        return {};
    }

    Status Record(const DrawFeedback& command) {
        const auto primitive = static_cast<u32>(command.primitive);
        if (primitive >= kTopologies.size() || command.address % 4 || queue.feedback) {
            return std::unexpected(InvalidCommand);
        }
        const auto control = Buffer(command.address, 8);
        if (!control) {
            return std::unexpected(control.error());
        }
        Draw draw{{kTopologies[primitive], Direct{}}, {}, {}, state};
        draw.byte_count = resources.ReportAddress(control->value);
        if (!draw.byte_count) {
            return std::unexpected(InvalidMemory);
        }
        return Graphics(std::move(draw));
    }

    Status Graphics(Draw draw) {
        const bool patch = draw.call.topology == Topology::Patches;
        const bool evaluation = queue.stages && (*queue.stages)[kEvaluationStage];
        if (patch != evaluation ||
            (patch && (!queue.patch.points || queue.feedback_stride || queue.feedback || draw.byte_count ||
                       !std::holds_alternative<Direct>(draw.call.arguments) ||
                       (draw.indices && draw.indices->restart)))) {
            return std::unexpected(InvalidCommand);
        }
        if (const auto& session = queue.feedback; session && !session->paused) {
            if (session->stride != queue.feedback_stride ||
                !std::holds_alternative<Direct>(draw.call.arguments)) {
                return std::unexpected(InvalidCommand);
            }
            const auto [address, size] = queue.feedback_output;
            auto output = Buffer(address, size);
            if (!output) {
                return std::unexpected(output.error());
            }
            batch.leases.push_back(session->counters.owner);
            auto cursor = session->counters.value;
            cursor.size = 4;
            draw.feedback = FeedbackTarget{output->value, cursor};
        }
        if (auto& color = draw.state.color) {
            color->blend = queue.blend.value_or(color->blend);
            color->write_mask = queue.write_mask.value_or(color->write_mask);
            if (queue.equations) {
                color->color = queue.equations->color;
                color->alpha = queue.equations->alpha;
            }
        }
        draw.fragment = queue.fragment;
        draw.raster = queue.raster;
        const auto* direct = std::get_if<Direct>(&draw.call.arguments);
        if ((!draw.raster.conservative && draw.raster.subpixel_bias != SubpixelBias{}) ||
            (draw.raster.conservative &&
             (draw.call.topology != Topology::Triangles || draw.indices || draw.feedback || draw.byte_count ||
              !direct || direct->count % 3 || direct->instances != 1 || direct->first_instance))) {
            Unimplemented("nvnCommandBufferDraw conservative raster");
            return std::unexpected(InvalidCommand);
        }
        if (queue.multisample.samples > 1 || (draw.state.color && draw.state.color->image.samples != 1)) {
            Unimplemented("nvnCommandBufferDraw multisample");
            return std::unexpected(InvalidCommand);
        }
        if (queue.offset_enabled) {
            draw.raster.slope_factor = queue.offset.factor;
            draw.raster.depth_bias = 2 * queue.offset.units;
            draw.raster.bias_clamp = queue.offset.clamp;
        }
        if (!queue.initial_upper_left) {
            draw.raster.clockwise = !draw.raster.clockwise;
        }
        if (const auto& depth = draw.state.depth) {
            if (queue.depth_bounds && depth->format == Format::D24UnormS8Uint) {
                Unimplemented("nvnCommandBufferDraw D24S8 depth bounds");
                return std::unexpected(InvalidCommand);
            }
            draw.depth_stencil = queue.depth_stencil;
            queue.front.Apply(draw.depth_stencil.front);
            queue.back.Apply(draw.depth_stencil.back);
            draw.depth_stencil.depth_bounds = queue.depth_bounds;
            if (depth->format != Format::D24UnormS8Uint && depth->format != Format::D32FloatS8Uint) {
                draw.depth_stencil.stencil_test = false;
            }
        }
        if (!budget.Charge(queue.attributes.size(), 0)) {
            return std::unexpected(LimitExceeded);
        }
        draw.attributes = queue.attributes;
        std::array<bool, 16> used{};
        for (const auto& attribute : draw.attributes) {
            if (attribute.stream >= queue.streams.size() || (queue.stages && !FloatInput(attribute.format))) {
                return std::unexpected(MissingResource);
            }
            used[attribute.stream] = true;
        }
        for (u32 slot = 0; slot < queue.streams.size(); ++slot) {
            if (!used[slot]) {
                continue;
            }
            const auto& binding = queue.vertex_buffers[slot];
            BufferRange buffer{};
            if (const auto* range = std::get_if<VertexRange>(&binding)) {
                auto pin = Buffer(range->address, range->size);
                if (!pin) {
                    return std::unexpected(pin.error());
                }
                buffer = pin->value;
            } else if (const auto* pin = std::get_if<Pinned<BufferRange>>(&binding)) {
                buffer = pin->value;
                batch.leases.push_back(pin->owner);
            } else {
                return std::unexpected(MissingResource);
            }
            const auto [stride, divisor] = queue.streams[slot];
            draw.streams.push_back({slot, buffer, stride, divisor ? std::optional{divisor} : std::nullopt});
        }
        return Emit(std::move(draw));
    }

    Status Record(const DrawArrays& draw) { return Record(DrawArraysInstanced{draw, 0, 1}); }

    Status Record(const DrawArraysInstanced& command) {
        const auto& [draw, base_instance, instances] = command;
        const auto primitive = static_cast<u32>(draw.primitive);
        if (primitive >= kTopologies.size() || draw.first < 0 || draw.count < 0 || base_instance < 0 ||
            instances < 0) {
            return std::unexpected(InvalidCommand);
        }
        if (!draw.count || !instances) {
            return {};
        }
        const Direct direct{static_cast<u32>(draw.count), static_cast<u32>(draw.first),
                            static_cast<u32>(instances), static_cast<u32>(base_instance)};
        return Graphics(Draw{{kTopologies[primitive], direct}, {}, {}, state});
    }

    Status Record(const DrawElements& draw) {
        return Record(
            DrawElementsBaseVertex{draw.primitive, draw.index_type, draw.count, 0, draw.index_buffer});
    }

    Status Record(const DrawElementsBaseVertex& draw) { return Record(DrawElementsInstanced{draw, 0, 1}); }

    Status Record(const DrawElementsInstanced& command) {
        const auto& [draw, base_instance, instances] = command;
        const auto primitive = static_cast<u32>(draw.primitive);
        const auto type = static_cast<u32>(draw.index_type);
        if (primitive >= kTopologies.size() || type >= kIndices.size() || draw.count < 0 ||
            base_instance < 0 || instances < 0) {
            return std::unexpected(InvalidCommand);
        }
        if (!draw.count || !instances) {
            return {};
        }
        const auto width = u64{1} << type;
        if (draw.index_buffer % width) {
            return std::unexpected(InvalidMemory);
        }
        auto range = Buffer(draw.index_buffer, static_cast<u64>(draw.count) * width);
        if (!range) {
            return std::unexpected(range.error());
        }
        const Direct direct{.count = static_cast<u32>(draw.count),
                            .instances = static_cast<u32>(instances),
                            .first_instance = static_cast<u32>(base_instance),
                            .base_vertex = draw.base_vertex};
        return Graphics(Draw{{kTopologies[primitive], direct},
                             IndexBuffer{range->value, kIndices[type], queue.restart},
                             {},
                             state});
    }

    Status Record(const SetPrimitiveRestart& restart) {
        queue.restart = restart.index;
        return {};
    }

    Status Record(const DrawIndirect& draw) {
        const auto primitive = static_cast<u32>(draw.primitive);
        if (primitive >= kTopologies.size()) {
            return std::unexpected(InvalidCommand);
        }
        const u32 bytes = draw.indices ? 20 : 16;
        Indirect args{{}, 1, bytes, {}};
        if (draw.arguments % 4 || (draw.count && draw.count->address % 4)) {
            return std::unexpected(InvalidMemory);
        }
        if (draw.count) {
            const auto [address, max, stride] = *draw.count;
            if (max <= 0 ||
                (stride && (stride < bytes || stride % 4 || stride > std::numeric_limits<u32>::max()))) {
                return std::unexpected(InvalidCommand);
            }
            args.max_count = static_cast<u32>(max);
            args.stride = stride ? static_cast<u32>(stride) : bytes;
            if (!budget.Charge(args.max_count - 1, 0)) {
                return std::unexpected(LimitExceeded);
            }
            auto count = Buffer(address, 4);
            if (!count) {
                return std::unexpected(count.error());
            }
            args.count = count->value;
        }
        auto commands = Buffer(draw.arguments, u64{args.max_count - 1} * args.stride + bytes);
        if (!commands) {
            return std::unexpected(commands.error());
        }
        args.commands = commands->value;
        std::optional<IndexBuffer> indices;
        if (draw.indices) {
            const auto type = static_cast<u32>(draw.indices->type);
            if (type >= kIndices.size()) {
                return std::unexpected(InvalidCommand);
            }
            const auto width = u64{1} << type;
            if (draw.indices->address % width) {
                return std::unexpected(InvalidMemory);
            }
            auto tail = resources.IndexRange(draw.indices->address);
            if (!tail || tail->value.size < width || !Valid(*tail, tail->value.size)) {
                return std::unexpected(MissingResource);
            }
            indices = IndexBuffer{tail->value, kIndices[type], queue.restart};
            batch.leases.push_back(std::move(tail->owner));
        }
        return Graphics(Draw{{kTopologies[primitive], args}, indices, {}, state});
    }

    Status Record(const DispatchCompute& groups) {
        if (groups.x < 0 || groups.y < 0 || groups.z < 0) {
            return std::unexpected(InvalidCommand);
        }
        if (!groups.x || !groups.y || !groups.z) {
            return {};
        }
        return Emit(Dispatch{
            {static_cast<u32>(groups.x), static_cast<u32>(groups.y), static_cast<u32>(groups.z)}, {}});
    }

    Status Record(const SetRenderTargets& targets) {
        queue.targets = targets;
        SetTargets(state, targets);
        return {};
    }

    Status Record(DiscardTarget target) {
        if (target == DiscardTarget::Color ? !state.color : !state.depth) {
            return std::unexpected(MissingResource);
        }
        return {};
    }

    Status Record(const SetViewport& viewport) {
        SetBounds(queue.viewport, viewport);
        SetBounds(state.viewport, viewport);
        return {};
    }

    Status Record(const SetScissor& scissor) {
        SetClip(queue.viewport, scissor.rect);
        SetClip(state.viewport, scissor.rect);
        return {};
    }

    Status Record(const gpu::ClearColor& clear) {
        if (!state.color) {
            return std::unexpected(MissingResource);
        }
        const auto& ms = queue.multisample;
        if (std::max(1u, ms.samples) != state.color->image.samples || (ms.samples > 1 && !ms.enabled)) {
            return std::unexpected(InvalidCommand);
        }
        const auto format = state.color->image.format;
        if ((format == Format::Rgba8Unorm && !std::holds_alternative<std::array<f32, 4>>(clear.value)) ||
            (format == Format::Rgba8Uint && !std::holds_alternative<std::array<u32, 4>>(clear.value)) ||
            (format == Format::Rgba8Sint && !std::holds_alternative<std::array<i32, 4>>(clear.value))) {
            return std::unexpected(InvalidCommand);
        }
        batch.commands.emplace_back(
            Clear{{clear, state.viewport ? state.viewport->scissor : std::nullopt}, state});
        return {};
    }

    Status Record(const ClearTexture& clear) {
        const auto& region = clear.image.value;
        Rendering texture{};
        texture.color = ColorTarget{region.image};
        texture.color_owner = clear.image.owner;
        SetClip(texture.viewport, region.region);
        batch.commands.emplace_back(Clear{{clear.color, region.region}, std::move(texture)});
        return {};
    }

    Status Record(const SetCopyStride& stride) {
        (stride.kind == SetCopyStride::Kind::Row ? queue.row_stride : queue.image_stride) = stride.bytes;
        return {};
    }

    Status Record(const CopyBuffers& copy) {
        auto source = Buffer(copy.source, copy.size);
        if (!source) {
            return std::unexpected(source.error());
        }
        auto destination = Buffer(copy.destination, copy.size);
        if (!destination) {
            return std::unexpected(destination.error());
        }
        const auto& src = source->value;
        const auto& dst = destination->value;
        if (src.pool == dst.pool && src.offset < dst.offset + dst.size &&
            dst.offset < src.offset + src.size) {
            return std::unexpected(InvalidCommand);
        }
        batch.commands.emplace_back(CopyCall{batch.submission, src, dst});
        return {};
    }

    Status Record(const CopyBufferImage& copy) {
        const auto& image = copy.image.value;
        const auto row = u64{image.region.width} * 4;
        const auto pitch = queue.row_stride ? queue.row_stride : row;
        if (pitch < row) {
            return std::unexpected(InvalidCommand);
        }
        auto buffer = Buffer(copy.buffer, pitch * (image.region.height - 1) + row);
        if (!buffer) {
            return std::unexpected(buffer.error());
        }
        batch.leases.push_back(copy.image.owner);
        if (copy.direction == CopyBufferImage::Direction::Upload) {
            batch.commands.emplace_back(CopyCall{.submission = batch.submission,
                                                 .source = buffer->value,
                                                 .destination = image,
                                                 .buffer_row_stride = queue.row_stride});
        } else {
            batch.commands.emplace_back(CopyCall{.submission = batch.submission,
                                                 .source = image,
                                                 .destination = buffer->value,
                                                 .buffer_row_stride = queue.row_stride,
                                                 .mirror_y = copy.mirror_y});
        }
        return {};
    }

    Status Record(const DrawTexture& draw) {
        if (!state.color) {
            return std::unexpected(MissingResource);
        }
        const auto& color = *state.color;
        const auto to = BlitBounds(draw.destination, color.image);
        if (!to || queue.multisample.samples > 1) {
            return UnsupportedTextureDraw();
        }
        const auto [x0, y0, x1, y1] = draw.destination;
        if (x0 >= x1 || y0 >= y1) {
            return {};
        }
        if (!inputs.upper_left || queue.raster.discard || !(queue.raster.sample_mask & 1) ||
            queue.raster.conservative || queue.raster.subpixel_bias != SubpixelBias{} ||
            queue.fragment.alpha_test != Compare::Always || queue.blend.value_or(color.blend) ||
            queue.write_mask.value_or(color.write_mask) != 0xf || queue.raster.alpha_to_coverage ||
            queue.raster.polygon != PolygonMode::Fill || queue.raster.cull != Cull::None ||
            (state.depth && (queue.depth_stencil.depth_test || queue.depth_stencil.depth_write ||
                             queue.depth_stencil.stencil_test || queue.depth_bounds))) {
            return UnsupportedTextureDraw();
        }
        if (state.viewport && state.viewport->scissor) {
            const auto [x, y, width, height] = *state.viewport->scissor;
            if (x > to->x || y > to->y || i64{x} + width < i64{to->x} + to->width ||
                i64{y} + height < i64{to->y} + to->height) {
                return UnsupportedTextureDraw();
            }
        }
        auto texture = resources.Texture(draw.handle, Pools());
        if (!texture || !texture->owner || !texture->value.description) {
            return std::unexpected(MissingResource);
        }
        const auto& sampler = *texture->value.description;
        const auto& image = texture->value.image;
        const auto from = BlitBounds(draw.source, image);
        if (!from || !from->width || !from->height || sampler.min_filter != SamplerFilter::Nearest ||
            sampler.mag_filter != SamplerFilter::Nearest || sampler.mip_filter != SamplerMipFilter::None ||
            sampler.address_u != SamplerAddress::ClampToEdge ||
            sampler.address_v != SamplerAddress::ClampToEdge) {
            return UnsupportedTextureDraw();
        }
        const auto& src = image.storage;
        const auto& dst = color.image.storage;
        if (src.pool == dst.pool && src.offset < dst.offset + dst.size &&
            dst.offset < src.offset + src.size) {
            return std::unexpected(InvalidCommand);
        }
        const auto [u0, v0, u1, v1] = draw.source;
        batch.leases.push_back(std::move(texture->owner));
        batch.leases.push_back(state.color_owner);
        batch.commands.emplace_back(TextureDraw{{.submission = batch.submission,
                                                 .source = ImageRegion{image, *from},
                                                 .destination = ImageRegion{color.image, *to},
                                                 .mirror_x = u0 > u1,
                                                 .mirror_y = v0 > v1}});
        return {};
    }

    Status Record(const CopyImages& copy) {
        batch.leases.push_back(copy.source.owner);
        batch.leases.push_back(copy.destination.owner);
        batch.commands.emplace_back(CopyCall{.submission = batch.submission,
                                             .source = copy.source.value,
                                             .destination = copy.destination.value,
                                             .mirror_x = copy.mirror_x,
                                             .mirror_y = copy.mirror_y});
        return {};
    }

    Status Record(const ClearDepthStencil& clear) {
        const u32 mask = static_cast<u32>(clear.stencil_mask) & 0xff;
        if (!clear.depth_mask && !mask) {
            return {};
        }
        if (!state.depth) {
            return std::unexpected(MissingResource);
        }
        gpu::ClearDepthStencil command{{}, {}, mask};
        if (clear.depth_mask) {
            command.depth = clear.depth;
        }
        if (mask) {
            command.stencil = static_cast<u32>(clear.stencil) & 0xff;
        }
        batch.commands.emplace_back(
            Clear{{command, state.viewport ? state.viewport->scissor : std::nullopt}, state});
        return {};
    }

    Status CheckDepth(std::string_view name) {
        if (!state.depth || !state.depth_owner) {
            return std::unexpected(MissingResource);
        }
        const auto& depth = *state.depth;
        if (depth.format != Format::D32Float || depth.samples != 1 || depth.extent.depth != 1 ||
            depth.layers != 1 || depth.levels != 1 || depth.base_layer || depth.base_mip) {
            Unimplemented(name);
            return std::unexpected(InvalidCommand);
        }
        const auto layout = image::DescribeMip(depth);
        const auto& storage = depth.storage;
        if (!layout || storage.size < layout->guest_bytes ||
            storage.offset > std::numeric_limits<u64>::max() - storage.size) {
            return std::unexpected(InvalidMemory);
        }
        batch.leases.push_back(state.depth_owner);
        return {};
    }

    Status Record(ResolveDepthBuffer) {
        if (auto status = CheckDepth("nvnCommandBufferResolveDepthBuffer"); !status) {
            return status;
        }
        batch.commands.emplace_back(BarrierKind::Images);
        return {};
    }

    Status Record(const ZCullTransfer& transfer) {
        const auto name = transfer.operation == ZCullTransfer::Save ? "nvnCommandBufferSaveZCullData"
                                                                    : "nvnCommandBufferRestoreZCullData";
        if (auto status = CheckDepth(name); !status) {
            return status;
        }
        const auto& depth = *state.depth;
        const auto width = depth.extent.width;
        const auto height = depth.extent.height;
        if (width > 16384 || height > 16384 || transfer.address % 32) {
            return std::unexpected(InvalidMemory);
        }
        const auto payload = ZCull::Payload(depth.extent);
        if (transfer.size < payload) {
            Unimplemented(transfer.operation == ZCullTransfer::Save
                              ? "nvnCommandBufferSaveZCullData (short range)"
                              : "nvnCommandBufferRestoreZCullData (short range)");
            return std::unexpected(InvalidCommand);
        }
        auto buffer = Buffer(transfer.address, transfer.size);
        if (!buffer) {
            return std::unexpected(buffer.error());
        }
        const auto pixels = resources.ReportAddress(depth.storage);
        const auto bounds = resources.ReportAddress(buffer->value);
        if (!pixels || !bounds || pixels->address > std::numeric_limits<u64>::max() - depth.storage.size ||
            bounds->address > std::numeric_limits<u64>::max() - transfer.size ||
            (pixels->address < bounds->address + transfer.size &&
             bounds->address < pixels->address + depth.storage.size)) {
            return std::unexpected(InvalidMemory);
        }
        buffer->value.size = payload;
        batch.commands.emplace_back(ZCull{transfer.operation, depth, buffer->value, *pixels, *bounds});
        return {};
    }

    Status Record(const Barrier& barrier) {
        if ((barrier.bits & ~0xff) != 0) {
            return std::unexpected(InvalidCommand);
        }
        batch.commands.emplace_back((barrier.bits & 0xf0) ? BarrierKind::All : BarrierKind::Order);
        return {};
    }

    Status Record(SetRenderEnable enable) {
        batch.commands.emplace_back(enable);
        return {};
    }

    Status Record(const SetRenderCondition& condition) {
        if (condition.address > std::numeric_limits<u64>::max() - sizeof(CounterData)) {
            return std::unexpected(InvalidMemory);
        }
        CompareReports compare{{}, condition.equal};
        for (std::size_t i = 0; i < compare.counts.size(); ++i) {
            const auto buffer = Buffer(condition.address + i * sizeof(CounterData), sizeof(u64));
            if (!buffer) {
                return std::unexpected(buffer.error());
            }
            const auto target = resources.ReportAddress(buffer->value);
            if (!target) {
                return std::unexpected(InvalidMemory);
            }
            compare.counts[i] = {buffer->value, *target};
        }
        batch.commands.emplace_back(compare);
        return {};
    }

    Status Record(ResetSamples reset) {
        batch.commands.emplace_back(reset);
        return {};
    }

    Status Record(const Report& report) {
        const auto size = std::holds_alternative<Counter>(report.source) ? sizeof(CounterData) : sizeof(u32);
        const auto buffer = Buffer(report.address, size);
        if (!buffer) {
            return std::unexpected(buffer.error());
        }
        const auto target = resources.ReportAddress(buffer->value);
        if (!target) {
            return std::unexpected(InvalidMemory);
        }
        batch.commands.emplace_back(WriteReport{buffer->value, *target, report.source});
        return {};
    }

    Status Split() {
        const auto id = static_cast<u64>(batch.submission.id);
        if (id == std::numeric_limits<u64>::max()) {
            return std::unexpected(LimitExceeded);
        }
        const Submission next{batch.submission.queue, SubmissionId{id + 1}};
        plan.batches.push_back(std::move(batch));
        batch = {};
        batch.submission = next;
        batch.programs = plan.batches.back().programs;
        return {};
    }

    Status Record(const EventCommand& command) {
        const auto* event = recorder.FindEvent(command.address);
        if (!event || event->serial != command.serial) {
            return std::unexpected(InvalidCommand);
        }
        using Kind = EventCommand::Kind;
        if (command.kind == Kind::Write || command.kind == Kind::Add) {
            batch.event_signal = EventSignal{event->word, command.value, command.kind == Kind::Add};
            batch.fenced = true;
            return {};
        }
        if (batch.event_wait || !batch.commands.empty()) {
            if (auto status = Split(); !status) {
                return status;
            }
        }
        batch.event_wait = EventWait{event->word, command.value, command.kind == Kind::GreaterEqualWrap};
        return {};
    }

    Status Record(const SyncCommand& command) {
        auto* sync = recorder.FindSync(command.address);
        if (!sync || sync->id != command.id) {
            return std::unexpected(InvalidCommand);
        }
        if (command.kind == SyncCommand::Kind::Fence) {
            plan.fences[sync] = batch.submission;
            batch.fenced = true;
            return {};
        }
        const auto pending = plan.fences.find(sync);
        const auto* target =
            pending == plan.fences.end() ? std::get_if<Submission>(&sync->fence) : &pending->second;
        if (!target) {
            if (std::holds_alternative<Sync::Available>(sync->fence)) {
                return {};
            }
            return std::unexpected(InvalidWait);
        }
        if (batch.event_wait || !batch.commands.empty()) {
            if (auto status = Split(); !status) {
                return status;
            }
        }
        batch.waits.push_back(*target);
        return {};
    }

    Status Expand(std::span<const Handle> handles) {
        if (!budget.Charge(handles.size(), 0)) {
            return std::unexpected(LimitExceeded);
        }
        struct List {
            std::vector<Command> commands;
            std::size_t upload_bytes{};
        };
        std::unordered_map<Handle, List> snapshots;
        std::vector<std::span<const Command>> stack;
        const auto enter = [&](Handle handle) -> Status {
            auto [it, inserted] = snapshots.try_emplace(handle);
            auto& list = it->second;
            if (inserted) {
                const auto bytes = budget.upload_bytes;
                auto snapshot = recorder.Snapshot(handle, budget);
                if (!snapshot) {
                    if (snapshot.error() == Error::LimitExceeded) {
                        return std::unexpected(LimitExceeded);
                    }
                    return std::unexpected(snapshot.error() == Error::InvalidHandle ? InvalidHandle
                                                                                    : InvalidMemory);
                }
                list.commands = std::move(*snapshot);
                list.upload_bytes = bytes - budget.upload_bytes;
            } else if (!budget.Charge(list.commands.size(), list.upload_bytes)) {
                return std::unexpected(LimitExceeded);
            }
            stack.emplace_back(list.commands);
            return {};
        };
        while (!handles.empty() || !stack.empty()) {
            if (!stack.empty() && stack.back().empty()) {
                stack.pop_back();
                continue;
            }
            if (stack.empty()) {
                auto result = enter(handles.front());
                if (!result) {
                    return result;
                }
                handles = handles.subspan(1);
                continue;
            }
            const auto& command = stack.back().front();
            stack.back() = stack.back().subspan(1);
            auto result = std::visit(
                [&]<class T>(const T& item) {
                    if constexpr (std::is_same_v<T, Call>) {
                        return enter(item.target);
                    } else {
                        if (batch.fenced) {
                            if (auto status = Split(); !status) {
                                return status;
                            }
                        }
                        return Record(item);
                    }
                },
                command);
            if (!result) {
                return result;
            }
        }
        return {};
    }
};

} // namespace

std::expected<Plan, ReplayError> Prepare(Submission submission, const Recorder& recorder,
                                         std::span<const Handle> handles, const Inputs& inputs,
                                         Resources& resources, QueueState& queue) {
    Builder builder{inputs, resources, queue, recorder};
    auto& batch = builder.batch;
    batch.submission = submission;
    batch.waits.assign(inputs.waits.begin(), inputs.waits.end());
    const auto save = [](Shaders& output, const std::optional<Pipeline>& pipeline) {
        if (pipeline) {
            const auto push = pipeline->push_constants;
            if (push.size() != pipeline->push_bytes || push.size() > 128 || push.size() % sizeof(u32)) {
                return false;
            }
            output.push_constants.assign(push.begin(), push.end());
            output.key = pipeline->program.key;
            const auto shaders = pipeline->program.shaders;
            output.hashes.assign(shaders.begin(), shaders.end());
            for (std::size_t i = 0; i < pipeline->descriptors.size(); ++i) {
                if (pipeline->descriptors[i].written) {
                    output.writes.push_back(i);
                }
            }
        }
        return true;
    };
    batch.programs = std::make_shared<Programs>();
    if (!save(batch.programs->graphics, inputs.graphics) || !save(batch.programs->compute, inputs.compute)) {
        return std::unexpected(InvalidCommand);
    }
    if (queue.targets) {
        SetTargets(builder.state, *queue.targets);
    }
    if (inputs.depth) {
        if (!inputs.depth->owner) {
            return std::unexpected(MissingResource);
        }
        builder.state.depth = inputs.depth->value;
        builder.state.depth_owner = inputs.depth->owner;
    }
    if (inputs.color) {
        if (!inputs.color->owner) {
            return std::unexpected(MissingResource);
        }
        builder.state.color = inputs.color->value;
        builder.state.color_owner = inputs.color->owner;
    }
    builder.state.viewport = inputs.viewport ? inputs.viewport : queue.viewport;
    auto result = builder.Expand(handles);
    if (!result) {
        return std::unexpected(result.error());
    }
    builder.plan.batches.push_back(std::move(batch));
    for (auto& part : builder.plan.batches) {
        for (auto& command : part.commands) {
            if (auto* draw = std::get_if<Draw>(&command); draw && draw->graphics) {
                const auto key = inputs.register_graphics(draw->graphics->shaders);
                if (!key) {
                    return std::unexpected(MissingResource);
                }
                draw->graphics->key = *key;
            }
        }
    }
    return std::move(builder.plan);
}

} // namespace lichii::gpu::nvn::detail
