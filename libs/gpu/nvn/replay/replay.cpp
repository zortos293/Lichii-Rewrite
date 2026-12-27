// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2022 yuzu Emulator Project
// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project
#include "gpu/nvn/replay/batch.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <deque>
#include <limits>

#include "base/unimplemented.hpp"
#include "gpu/image/layout.hpp"

namespace lichii::gpu::nvn {
namespace {

using Push = std::array<u32, kGraphicsPushBytes / sizeof(u32)>;

Push DrawPush(const DrawState& draw, Topology topology, const detail::GraphicsSelection& program) {
    Push words{};
    constexpr u32 one = std::bit_cast<u32>(1.0f);
    words[1] = program.near_zero ? 0 : one;
    words[11] = draw.colors.front()->image.extent.height;
    words[12] = topology == Topology::Points ? std::bit_cast<u32>(draw.raster.point_size) : one;
    std::ranges::copy(std::bit_cast<std::array<u32, 2>>(program.patch.inner), words.begin() + 14);
    std::ranges::copy(std::bit_cast<std::array<u32, 4>>(program.patch.outer), words.begin() + 16);
    const auto& view = draw.viewports.front();
    words[20] = std::bit_cast<u32>(view.x);
    words[21] = std::bit_cast<u32>(view.y);
    words[22] = std::bit_cast<u32>(view.width);
    words[23] = std::bit_cast<u32>(view.height);
    return words;
}

bool WritesStencil(const StencilFace& face) {
    return face.write_mask && (face.fail != StencilOp::Keep || face.depth_fail != StencilOp::Keep ||
                               face.pass != StencilOp::Keep);
}

bool Write(const detail::WriteReport& report, Renderer& renderer, QueueId queue, u64 baseline) {
    const auto& [memory, address] = report.target;
    if (const auto* value = std::get_if<u32>(&report.source)) {
        return memory.Write(address, *value);
    }
    u64 count{};
    if (std::get<Counter>(report.source) == Counter::SamplesPassed) {
        const auto samples = renderer.SamplesPassed(queue);
        if (!samples) {
            Unimplemented("nvnCommandBufferReportCounter");
            return false;
        }
        count = *samples - baseline;
    }
    const auto ns = renderer.TimestampNanoseconds();
    if (!ns) {
        Unimplemented("nvnCommandBufferReportCounter");
        return false;
    }
    return memory.Write(address, CounterData{count, GraphicsTicks(*ns)});
}

struct ZCullCache {
    struct Bounds {
        f32 low = std::numeric_limits<f32>::infinity();
        f32 high = -std::numeric_limits<f32>::infinity();

        void Include(f32 value) {
            if (std::isnan(value)) {
                low = -std::numeric_limits<f32>::infinity();
                high = std::numeric_limits<f32>::infinity();
            } else {
                low = std::min(low, value);
                high = std::max(high, value);
            }
        }
    };
    static_assert(sizeof(Bounds) == 2 * sizeof(f32));
    std::optional<ImageView> source;
    std::vector<Bounds> tiles;

    bool Rebuild(const ImageView& depth, const ReportTarget& target) {
        const auto layout = image::DescribeMip(depth);
        const auto pixels = target.memory.ReadBytes({target.address, layout->guest_bytes});
        if (pixels.empty()) {
            return false;
        }
        const auto width = depth.extent.width;
        const auto height = depth.extent.height;
        const auto columns = ZCullTransfer::Tiles(width);
        constexpr auto tile = ZCullTransfer::kTile;
        tiles.assign(columns * ZCullTransfer::Tiles(height), {});
        for (u32 y = 0; y < height; ++y) {
            for (u32 x = 0; x < width; ++x) {
                f32 value;
                std::memcpy(&value, pixels.data() + layout->ByteOffset(x * sizeof(value), y, 0),
                            sizeof(value));
                tiles[y / tile * columns + x / tile].Include(value);
            }
        }
        source = depth;
        return true;
    }

    bool Transfer(const detail::ZCull& command, Resources& resources) {
        auto depth = command.depth;
        depth.storage.generation = resources.Generation(depth.storage);
        if (source != depth && !Rebuild(depth, command.pixels)) {
            return false;
        }
        const auto& [memory, address] = command.bounds;
        auto range = command.buffer;
        range.size = tiles.size() * sizeof(Bounds);
        range.generation = resources.Generation(range);
        const GuestRange payload{address, range.size};
        if (command.operation == ZCullTransfer::Save) {
            const auto target = memory.View(payload);
            if (target.empty()) {
                return false;
            }
            std::memcpy(target.data(), tiles.data(), range.size);
            resources.Written(range);
        } else {
            const auto saved = memory.ReadBytes(payload);
            if (saved.empty()) {
                return false;
            }
            for (std::size_t i = 0; i < tiles.size(); ++i) {
                Bounds candidate;
                std::memcpy(&candidate, saved.data() + i * sizeof(Bounds), sizeof(Bounds));
                if (!(candidate.low <= tiles[i].low && candidate.high >= tiles[i].high)) {
                    source.reset();
                    return true;
                }
                tiles[i] = candidate;
            }
        }
        return true;
    }
};

bool Execute(detail::Batch& batch, Renderer& renderer, Resources& resources, u64& baseline,
             bool& render_enabled, ZCullCache& zcull) {
    const auto submission = batch.submission;
    const auto& programs = *batch.programs;
    const auto refresh = [&](BufferRange& range) { range.generation = resources.Generation(range); };
    const auto bindings = [&](const detail::Shaders& shaders, std::vector<Binding>& values) {
        for (auto& value : values) {
            if (auto* buffer = std::get_if<BufferRange>(&value.resource)) {
                refresh(*buffer);
            } else if (auto* texture = std::get_if<SampledImage>(&value.resource)) {
                refresh(texture->image.storage);
            }
        }
        return Bindings{{shaders.key, shaders.hashes}, values, shaders.push_constants};
    };
    const auto written = [&](const detail::Shaders& shaders, const std::vector<Binding>& values) {
        for (auto index : shaders.writes) {
            resources.Written(std::get<BufferRange>(values[index].resource));
        }
    };
    const auto state = [&](detail::Rendering& snapshot) {
        DrawState draw{.submission = submission, .depth = snapshot.depth};
        if (draw.depth) {
            refresh(draw.depth->storage);
        }
        if (snapshot.color) {
            refresh(snapshot.color->image.storage);
            draw.colors = {&snapshot.color, 1};
        }
        if (snapshot.viewport) {
            draw.viewports = {&*snapshot.viewport, 1};
        }
        return draw;
    };
    const auto transfer = [&](CopyCall& copy) {
        const auto storage = [](auto& endpoint) -> BufferRange& {
            if (auto* buffer = std::get_if<BufferRange>(&endpoint)) {
                return *buffer;
            }
            return std::get<ImageRegion>(endpoint).image.storage;
        };
        refresh(storage(copy.source));
        auto& destination = storage(copy.destination);
        refresh(destination);
        renderer.Copy(copy);
        resources.Written(destination);
    };
    for (auto& command : batch.commands) {
        if (!render_enabled && (std::holds_alternative<detail::Draw>(command) ||
                                std::holds_alternative<detail::Clear>(command) ||
                                std::holds_alternative<detail::TextureDraw>(command))) {
            continue;
        }
        if (auto* draw = std::get_if<detail::Draw>(&command)) {
            if (const auto& source = draw->byte_count) {
                renderer.WillRead({source->address, 8});
                const auto words = source->memory.Read<std::array<u32, 2>>(source->address);
                if (!words) {
                    return false;
                }
                const auto [stride, bytes] = *words;
                if (!stride || stride > 512 || stride % 4 || bytes % stride) {
                    return false;
                }
                if (!bytes) {
                    continue;
                }
                draw->call.arguments = Direct{bytes / stride};
            }
            auto current = state(draw->state);
            current.feedback = draw->feedback;
            if (current.feedback) {
                refresh(current.feedback->output);
                refresh(current.feedback->counter);
            }
            current.bindings = bindings(programs.graphics, draw->bindings);
            current.raster = draw->raster;
            current.alpha_test = draw->fragment.alpha_test;
            current.alpha_reference = draw->fragment.alpha_reference;
            current.blend_constant = draw->fragment.blend_constant;
            current.depth_stencil = draw->depth_stencil;
            current.attributes = draw->attributes;
            for (auto& stream : draw->streams) {
                refresh(stream.buffer);
            }
            current.streams = draw->streams;
            Push push;
            if (const auto& program = draw->graphics) {
                current.patch_control_points = program->patch.points;
                push = DrawPush(current, draw->call.topology, *program);
                if (const auto* direct = std::get_if<Direct>(&draw->call.arguments);
                    direct && direct->first_instance) {
                    const auto caps = renderer.ShaderCaps(shader::Stage::Vertex);
                    if (!caps || !caps->draw_parameters) {
                        push[0] = direct->first_instance;
                    }
                }
                current.bindings.program = {program->key, Hashes(program->shaders)};
                current.bindings.push_constants = std::as_bytes(std::span{push});
            }
            current.indices = draw->indices;
            if (current.indices) {
                refresh(current.indices->buffer);
            }
            if (auto* indirect = std::get_if<Indirect>(&draw->call.arguments)) {
                refresh(indirect->commands);
                if (indirect->count) {
                    refresh(*indirect->count);
                }
            }
            renderer.Draw(current, draw->call);
            if (current.feedback) {
                resources.Written(current.feedback->output);
                resources.Written(current.feedback->counter);
            }
            if (draw->state.color && draw->state.color->write_mask) {
                resources.Written(draw->state.color->image.storage);
            }
            const auto& depth = current.depth_stencil;
            const bool stencil_write =
                depth.stencil_test && (WritesStencil(depth.front) || WritesStencil(depth.back));
            if (current.depth && (depth.depth_write || stencil_write)) {
                resources.Written(current.depth->storage);
            }
            if (!draw->graphics) {
                written(programs.graphics, draw->bindings);
            }
        } else if (auto* dispatch = std::get_if<detail::Dispatch>(&command)) {
            renderer.Dispatch({submission, bindings(programs.compute, dispatch->bindings), dispatch->groups});
            written(programs.compute, dispatch->bindings);
        } else if (auto* clear = std::get_if<detail::Clear>(&command)) {
            const auto current = state(clear->state);
            renderer.Clear(current, clear->call);
            resources.Written(std::holds_alternative<gpu::ClearColor>(clear->call.value)
                                  ? clear->state.color->image.storage
                                  : current.depth->storage);
        } else if (auto* texture = std::get_if<detail::TextureDraw>(&command)) {
            transfer(texture->blit);
        } else if (auto* copy = std::get_if<CopyCall>(&command)) {
            transfer(*copy);
        } else if (const auto* enable = std::get_if<SetRenderEnable>(&command)) {
            render_enabled = enable->enabled;
        } else if (auto* compare = std::get_if<detail::CompareReports>(&command)) {
            const auto read = [&](detail::CompareReports::Count& count) {
                refresh(count.range);
                return count.target.memory.Read<u64>(count.target.address);
            };
            const auto first = read(compare->counts[0]);
            const auto second = read(compare->counts[1]);
            if (!first || !second) {
                return false;
            }
            render_enabled = (*first == *second) == compare->equal;
        } else if (std::holds_alternative<ResetSamples>(command)) {
            const auto samples = renderer.SamplesPassed(submission.queue);
            if (!samples) {
                Unimplemented("nvnCommandBufferResetCounter");
                return false;
            }
            baseline = *samples;
        } else if (auto* report = std::get_if<detail::WriteReport>(&command)) {
            refresh(report->range);
            if (!Write(*report, renderer, submission.queue, baseline)) {
                return false;
            }
            resources.Written(report->range);
        } else if (const auto* data = std::get_if<detail::ZCull>(&command)) {
            renderer.Barrier(submission, BarrierKind::All);
            if (!zcull.Transfer(*data, resources)) {
                return false;
            }
        } else {
            const auto kind = std::get<BarrierKind>(command);
            if (kind == BarrierKind::All) {
                zcull.source.reset();
            }
            renderer.Barrier(submission, kind);
        }
    }
    return true;
}

} // namespace

struct Replay::Queue {
    SyncpointId point;
    u64 promised{}, finished{};
    u64 sample_baseline{};
    bool render_enabled{true};
    bool closed{};
    ZCullCache zcull;
    detail::QueueState state;
    std::deque<detail::Batch> pending, issued;
};

Replay::Replay(Renderer& renderer, Resources& resources) : renderer_{renderer}, resources_{resources} {}
Replay::~Replay() = default;

bool Replay::Open(QueueId queue, SyncpointId point, bool upper_left) {
    if (std::ranges::any_of(queues_, [point](const auto& entry) { return entry.second.point == point; })) {
        return false;
    }
    const auto [it, inserted] = queues_.try_emplace(queue, point);
    if (inserted) {
        it->second.state.initial_upper_left = upper_left;
    }
    return inserted;
}

bool Replay::Close(QueueId queue) {
    const auto it = queues_.find(queue);
    if (it == queues_.end() || it->second.closed || it->second.promised != it->second.finished) {
        return false;
    }
    for (const auto& [_, other] : queues_) {
        for (const auto& batch : other.pending) {
            for (auto wait : batch.waits) {
                if (wait.queue == queue && !Finished(wait)) {
                    return false;
                }
            }
        }
    }
    it->second.state = {};
    it->second.zcull = {};
    it->second.closed = true;
    return true;
}

std::expected<Submission, ReplayError> Replay::Submit(QueueId queue, const Recorder& recorder,
                                                      std::span<const Handle> handles, Inputs inputs) {
    if (failed_) {
        return std::unexpected(ReplayError::InvalidMemory);
    }
    const auto it = queues_.find(queue);
    if (it == queues_.end() || it->second.closed) {
        return std::unexpected(ReplayError::InvalidQueue);
    }
    auto& stream = it->second;
    if (stream.promised == std::numeric_limits<u64>::max()) {
        return std::unexpected(ReplayError::LimitExceeded);
    }
    for (auto wait : inputs.waits) {
        const auto source = queues_.find(wait.queue);
        if (source == queues_.end() || wait.id == SubmissionId{} ||
            ((wait.queue == queue || source->second.closed) &&
             static_cast<u64>(wait.id) > source->second.promised)) {
            return std::unexpected(ReplayError::InvalidWait);
        }
    }
    const Submission submission{queue, SubmissionId{stream.promised + 1}};
    auto state = stream.state;
    auto plan = detail::Prepare(submission, recorder, handles, inputs, resources_, state);
    if (!plan) {
        return std::unexpected(plan.error());
    }
    const auto tail = plan->batches.back().submission;
    for (auto& batch : plan->batches) {
        stream.pending.push_back(std::move(batch));
    }
    stream.state = std::move(state);
    stream.promised = static_cast<u64>(tail.id);
    for (const auto& [sync, fence] : plan->fences) {
        sync->fence = fence;
    }
    return tail;
}

std::size_t Replay::Pump() {
    if (failed_) {
        return 0;
    }
    std::size_t count{};
    for (auto& [_, stream] : queues_) {
        while (!stream.pending.empty()) {
            if (!stream.issued.empty() && stream.issued.back().fenced) {
                break;
            }
            auto& batch = stream.pending.front();
            if (!std::ranges::all_of(batch.waits, [this](Submission wait) { return Finished(wait); })) {
                break;
            }
            if (const auto& wait = batch.event_wait) {
                if (!stream.issued.empty()) {
                    break;
                }
                const auto word = wait->word.Read();
                if (!word) {
                    failed_ = true;
                    return count;
                }
                const auto delta = *word - wait->value;
                if (wait->greater_equal_wrap ? delta >= 0x80000000u : delta != 0) {
                    break;
                }
            }
            const auto submission = batch.submission;
            for (auto wait : batch.waits) {
                renderer_.Wait(submission, queues_.at(wait.queue).point, static_cast<u64>(wait.id));
            }
            if (!Execute(batch, renderer_, resources_, stream.sample_baseline, stream.render_enabled,
                         stream.zcull)) {
                failed_ = true;
                return count;
            }
            renderer_.Signal(submission, stream.point, static_cast<u64>(submission.id));
            renderer_.Submit(submission);
            stream.issued.push_back(std::move(batch));
            stream.pending.pop_front();
            ++count;
        }
    }
    return count;
}

bool Replay::Complete(Submission submission) {
    const auto it = queues_.find(submission.queue);
    if (failed_ || it == queues_.end() || it->second.issued.empty() ||
        it->second.issued.front().submission.id != submission.id) {
        return false;
    }
    auto& stream = it->second;
    const auto& signal = stream.issued.front().event_signal;
    if (signal && !signal->word.Signal(signal->add, signal->value)) {
        failed_ = true;
        return false;
    }
    stream.issued.pop_front();
    ++stream.finished;
    return true;
}

bool Replay::Finished(Submission submission) const {
    const auto it = queues_.find(submission.queue);
    return it != queues_.end() && submission.id != SubmissionId{} &&
           static_cast<u64>(submission.id) <= it->second.finished;
}

} // namespace lichii::gpu::nvn
