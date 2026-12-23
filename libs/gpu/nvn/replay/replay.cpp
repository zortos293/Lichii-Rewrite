// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
#include "gpu/nvn/replay/batch.hpp"

#include <algorithm>
#include <deque>
#include <limits>

namespace lichii::gpu::nvn {
namespace {

void Execute(detail::Batch& batch, Renderer& renderer, Resources& resources) {
    const auto submission = batch.submission;
    const auto refresh = [&](BufferRange& range) { range.generation = resources.Generation(range); };
    const auto bindings = [&](const detail::Shaders& shaders, std::vector<Binding>& values) {
        for (auto& value : values) {
            if (auto* buffer = std::get_if<BufferRange>(&value.resource)) {
                refresh(*buffer);
            } else {
                refresh(std::get<SampledImage>(value.resource).image.storage);
            }
        }
        return Bindings{{shaders.key, shaders.hashes}, values, shaders.push_constants};
    };
    const auto written = [&](const detail::Shaders& shaders, const std::vector<Binding>& values) {
        for (auto index : shaders.writes) {
            resources.Written(std::get<BufferRange>(values[index].resource));
        }
    };
    const auto state = [&] {
        DrawState draw{.submission = submission, .depth = batch.depth};
        if (draw.depth) {
            refresh(draw.depth->storage);
        }
        return draw;
    };
    for (auto& command : batch.commands) {
        if (auto* draw = std::get_if<detail::Draw>(&command)) {
            auto current = state();
            if (batch.color) {
                refresh(batch.color->image.storage);
                current.colors = {&batch.color, 1};
            }
            if (batch.viewport) {
                current.viewports = {&*batch.viewport, 1};
            }
            current.bindings = bindings(batch.graphics, draw->bindings);
            current.indices = draw->indices;
            if (current.indices) {
                refresh(current.indices->buffer);
            }
            renderer.Draw(current, draw->call);
            if (batch.color && batch.color->write_mask) {
                resources.Written(batch.color->image.storage);
            }
            written(batch.graphics, draw->bindings);
        } else if (auto* dispatch = std::get_if<detail::Dispatch>(&command)) {
            renderer.Dispatch({submission, bindings(batch.compute, dispatch->bindings), dispatch->groups});
            written(batch.compute, dispatch->bindings);
        } else if (const auto* clear = std::get_if<gpu::ClearDepthStencil>(&command)) {
            const auto current = state();
            renderer.Clear(current, {*clear});
            resources.Written(current.depth->storage);
        } else if (auto* copy = std::get_if<detail::Upload>(&command)) {
            refresh(copy->source);
            refresh(copy->destination);
            renderer.Copy({submission, copy->source, copy->destination});
            resources.Written(copy->destination);
        } else {
            renderer.Barrier(submission, std::get<BarrierKind>(command));
        }
    }
}

} // namespace

struct Replay::Queue {
    SyncpointId point;
    u64 promised{}, finished{};
    bool closed{};
    detail::Slots slots;
    std::deque<detail::Batch> pending, issued;
};

Replay::Replay(Renderer& renderer, Resources& resources) : renderer_{renderer}, resources_{resources} {}
Replay::~Replay() = default;

bool Replay::Open(QueueId queue, SyncpointId point) {
    if (std::ranges::any_of(queues_, [point](const auto& entry) { return entry.second.point == point; })) {
        return false;
    }
    return queues_.try_emplace(queue, point).second;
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
    it->second.slots.clear();
    it->second.closed = true;
    return true;
}

std::expected<Submission, ReplayError> Replay::Submit(QueueId queue, const Recorder& recorder,
                                                      std::span<const Handle> handles, Inputs inputs) {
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
    auto slots = stream.slots;
    auto batch = detail::Prepare(submission, recorder, handles, inputs, resources_, slots);
    if (!batch) {
        return std::unexpected(batch.error());
    }
    stream.pending.push_back(std::move(*batch));
    stream.slots = std::move(slots);
    ++stream.promised;
    return submission;
}

std::size_t Replay::Pump() {
    std::size_t count{};
    for (auto& [_, stream] : queues_) {
        while (!stream.pending.empty()) {
            auto& batch = stream.pending.front();
            if (!std::ranges::all_of(batch.waits, [this](Submission wait) { return Finished(wait); })) {
                break;
            }
            const auto submission = batch.submission;
            for (auto wait : batch.waits) {
                renderer_.Wait(submission, queues_.at(wait.queue).point, static_cast<u64>(wait.id));
            }
            Execute(batch, renderer_, resources_);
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
    if (it == queues_.end() || it->second.issued.empty() ||
        it->second.issued.front().submission.id != submission.id) {
        return false;
    }
    auto& stream = it->second;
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
