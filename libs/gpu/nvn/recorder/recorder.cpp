// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// Ported from nxnative (MIT), Copyright (c) 2026 seedds: dm/gfx/nvn/hle_nvn.c
#include "gpu/nvn/recorder/recorder.hpp"

#include <algorithm>
#include <bit>
#include <iterator>
#include <limits>
#include <utility>

#include "gpu/nvn/api/bindings.hpp"

namespace lichii::gpu::nvn {
namespace {

constexpr i32 kCompute = 5;
constexpr u64 kLink = 0x10;

struct Cost {
    u64 command, control{};
};

Cost Count(const DrawArrays&) {
    return {32};
}
Cost Count(const DrawElements&) {
    return {24};
}
Cost Count(const DrawElementsBaseVertex&) {
    return {48};
}
Cost Count(const DrawArraysInstanced&) {
    return {32};
}
Cost Count(const DrawElementsInstanced&) {
    return {44};
}
Cost Count(const DrawIndirect& draw) {
    return {draw.indices ? 56u : 48u};
}
Cost Count(const SetPrimitiveRestart& restart) {
    return {restart.index ? 12u : 4u};
}
Cost Count(const SetRenderEnable&) {
    return {4};
}
Cost Count(const SetRenderCondition&) {
    return {16};
}
Cost Count(const DispatchCompute&) {
    return {40, 0x10};
}
Cost Count(const Barrier&) {
    return {12};
}
Cost Count(ResolveDepthBuffer) {
    return {};
}
Cost Count(const ZCullTransfer&) {
    return {};
}
Cost Count(const ResetSamples&) {
    return {8};
}
Cost Count(const Report&) {
    return {24};
}
Cost Count(const SyncCommand&) {
    return {16};
}
Cost Count(const EventCommand&) {
    return {24};
}
Cost Count(const SetRenderTargets& targets) {
    return {targets.depth ? 328u : 96u};
}
Cost Count(DiscardTarget) {
    return {4};
}
Cost Count(const SetViewport& viewport) {
    return {viewport.plural ? 40u : 36u};
}
Cost Count(const SetScissor&) {
    return {12};
}
Cost Count(const gpu::ClearColor& clear) {
    return {std::holds_alternative<std::array<f32, 4>>(clear.value) ? 48u : 32u};
}
Cost Count(const ClearTexture&) {
    return {128};
}
Cost Count(const ClearBuffer&) {
    return {32};
}
Cost Count(const SetCopyStride&) {
    return {24};
}
Cost Count(const CopyBuffers&) {
    return {32};
}
Cost Count(const CopyBufferImage&) {
    return {120};
}
Cost Count(const CopyImages&) {
    return {200};
}
Cost Count(const DrawTexture&) {
    return {48};
}
Cost Count(const SetPointSize&) {
    return {12};
}
Cost Count(const SetLineWidth&) {
    return {12};
}
Cost Count(const ClearDepthStencil&) {
    return {0};
}
Cost Count(const BindProgram&) {
    return {128};
}
Cost Count(const SetViewportSwizzle&) {
    return {80};
}
Cost Count(const SetPatchSize&) {
    return {4};
}
Cost Count(const SetInnerLevels&) {
    return {12};
}
Cost Count(const SetOuterLevels&) {
    return {20};
}
Cost Count(const BindTexture& bind) {
    return bind.stage == kCompute ? Cost{0, 0x10} : Cost{20};
}
Cost Count(const SetDescriptorPool&) {
    return {0};
}
Cost Count(const BindBuffer& bind) {
    if (bind.plural) {
        return {32, bind.stage == kCompute ? 0x18u : 0u};
    }
    return bind.stage == kCompute ? Cost{0, 0x18} : Cost{20};
}
Cost TextureCost(i32 stage, u64 count) {
    return {32 + 8 * count, stage == kCompute ? 0x10 * count : 0};
}
Cost Count(const BindTextures& bind) {
    return TextureCost(bind.stage, bind.handles.size());
}
Cost Count(const DeferredBindings& bind) {
    if (bind.textures) {
        return TextureCost(bind.stage, bind.source.size / sizeof(u64));
    }
    return {32, bind.stage == kCompute ? 0x18 * (bind.source.size / sizeof(VertexRange)) : 0};
}
Cost Count(const BindCoverage& table) {
    return {table.values ? 24u : 4u};
}
Cost Count(const SetScratch&) {
    return {0};
}
Cost Count(const BindBlend&) {
    return {40};
}
Cost Count(const BindColor&) {
    return {12};
}
Cost Count(const SetAlphaRef&) {
    return {8};
}
Cost Count(const SetBlendColor&) {
    return {20};
}
Cost Count(const BindChannelMask&) {
    return {20};
}
Cost Count(const BindMultisample&) {
    return {40};
}
Cost Count(const SetRasterizerDiscard&) {
    return {4};
}
Cost Count(const SetDepthClamp&) {
    return {8};
}
Cost Count(const SetProvokingVertex&) {
    return {16};
}
Cost Count(const BindPolygon&) {
    return {20};
}
Cost Count(const SetPolygonOffsetClamp&) {
    return {24};
}
Cost Count(const SetSampleMask&) {
    return {16};
}
Cost Count(const SetStencil& set) {
    return {4u * static_cast<u32>(std::popcount(set.faces))};
}
Cost Count(const SetViewportDepthRange&) {
    return {28};
}
Cost Count(const SetDepthBounds& command) {
    return {command.bounds ? 16u : 4u};
}
Cost Count(const SetConservative&) {
    return {24};
}
Cost Count(const SetDilation&) {
    return {24};
}
Cost Count(const SetSubpixelBias&) {
    return {128};
}
Cost Count(const BindDepthStencil&) {
    return {8};
}
Cost Count(const BindAttributes&) {
    return {68};
}
Cost Count(const BindStreams& bind) {
    return {64 + 4 * bind.streams.size()};
}
Cost Count(const BindVertexBuffers& bind) {
    return {bind.single ? 24 : 16 + 16 * bind.ranges.size()};
}
Cost Count(const BindFeedback&) {
    return {32};
}
Cost Count(const FeedbackControl&) {
    return {24};
}
Cost Count(const DrawFeedback&) {
    return {24};
}
Cost Count(const UpdateUniform& update) {
    return {36 + ((update.data.size() + 3) & ~u64{3})};
}
Cost Count(const Call&) {
    return {0};
}

bool Overlaps(GuestRange a, GuestRange b) {
    return a.address < b.address + b.size && b.address < a.address + a.size;
}

struct Header {
    u32 function;
    u32 size;
};

} // namespace

bool EventWord::Signal(bool add, u32 value) const {
    auto bytes = memory.View({address.value, sizeof(value)});
    if (bytes.empty()) {
        return false;
    }
    if (add) {
        u32 previous;
        std::memcpy(&previous, bytes.data(), sizeof(previous));
        value += previous;
    }
    std::memcpy(bytes.data(), &value, sizeof(value));
    return true;
}

bool Recorder::Release(Handle handle) {
    const auto it = lists_.find(handle);
    if (it == lists_.end()) {
        return false;
    }
    for (const auto* ranges : {&it->second.commands, &it->second.controls}) {
        for (const auto& range : *ranges) {
            occupied_.erase(range.address);
        }
    }
    lists_.erase(it);
    return true;
}

void Recorder::Retire(GuestRange range) {
    auto it = occupied_.upper_bound(range.address);
    if (it != occupied_.begin() && std::prev(it)->second.end > range.address) {
        Release(std::prev(it)->second.handle);
    }
    for (;;) {
        it = occupied_.lower_bound(range.address);
        if (it == occupied_.end() || it->first >= range.address + range.size) {
            break;
        }
        Release(it->second.handle);
    }
    const auto hit = [range](GuestRange other) { return Overlaps(range, other); };
    const auto overwritten = [&](const Recording& list) {
        return std::ranges::any_of(list.commands, hit) || std::ranges::any_of(list.controls, hit);
    };
    for (auto& [_, buffer] : buffers_) {
        if (buffer.open && overwritten(buffer.open->list)) {
            buffer.open->overwritten = true;
        }
    }
}

void Recorder::Retire(const Pool& pool) {
    if (pool.description.storage.address) {
        Retire(pool.description.storage);
    }
    for (auto it = lists_.begin(); it != lists_.end();) {
        const auto current = it++;
        if (current->second.images.contains(pool.id)) {
            Release(current->first);
        }
    }
    for (auto& [_, buffer] : buffers_) {
        if (buffer.open && buffer.open->list.images.contains(pool.id)) {
            buffer.open->overwritten = true;
            buffer.open->list.records.clear();
        }
        if (buffer.pool == pool.id) {
            buffer.command = {{}, 0, buffer.command.callback};
            buffer.pool = {};
        }
    }
}

Result Recorder::AddCommand(Buffer& buffer, u64 pool, i64 offset, u64 size) {
    const auto* object = pools_.Find(pool);
    if (!object || object->Physical()) {
        return std::unexpected(Error::InvalidObject);
    }
    const auto range = object->Slice(offset, size);
    if (!range) {
        return std::unexpected(Error::InvalidMemory);
    }
    buffer.command = {*range, 0, buffer.command.callback};
    buffer.pool = object->id;
    if (buffer.open && !buffer.open->list.commands.empty()) {
        buffer.open->spilled = true;
    }
    return 0;
}

Result Recorder::AddControl(Buffer& buffer, GuestRange range) {
    range.size = std::max(range.size, kLink);
    if (memory_.View(range).empty()) {
        return std::unexpected(Error::InvalidMemory);
    }
    auto& window = buffer.control;
    if (buffer.open && buffer.open->started && window.range.address && window.Free() >= kLink) {
        Charge(window, buffer.open->list.controls, kLink);
    }
    window = {range, 0, window.callback};
    return 0;
}

void Recorder::Charge(Window& window, std::vector<GuestRange>& ranges, u64 bytes) {
    const GuestRange written{window.range.address + window.used, bytes};
    Retire(written);
    if (!ranges.empty() && ranges.back().address + ranges.back().size == written.address) {
        ranges.back().size += bytes;
    } else {
        ranges.push_back(written);
    }
    window.used += bytes;
}

void Recorder::Ask(Buffer& buffer, Event event, u64 required) {
    if (buffer.callback) {
        const auto minimum = std::max<u64>(event == Event::Command ? 0x200 : 0x100, required);
        const Request request{buffer.callback, buffer.address, buffer.data, event, minimum};
        if (auto* guest = std::get_if<GuestRefill>(&refill_)) {
            guest->request = request;
            auto& work = buffer.open->refill;
            if (!work) {
                work = std::make_unique<RefillWork>();
            }
            return;
        }
        refilling_ = buffer.address;
        std::get<Refill>(refill_)(request);
        refilling_.reset();
    }
}

std::optional<Request> Recorder::TakeCallback() {
    if (auto* guest = std::get_if<GuestRefill>(&refill_)) {
        return std::exchange(guest->request, {});
    }
    return {};
}

void Recorder::Control(Buffer& buffer, u64 bytes, u64 need) {
    auto& window = buffer.control;
    if (!window.range.address) {
        return;
    }
    const auto required = kLink + std::max(bytes, need);
    auto& work = buffer.open->refill;
    if (!work && window.callback && window.Free() < required) {
        Ask(buffer, Event::Control, required);
    }
    if (work) {
        work->entries.emplace_back(ControlEntry{bytes, required});
        return;
    }
    if (window.callback && window.Free() < required) {
        return;
    }
    ChargeControl(buffer, bytes);
}

void Recorder::ChargeControl(Buffer& buffer, u64 bytes) {
    auto& window = buffer.control;
    if (window.Free() >= bytes) {
        Charge(window, buffer.open->list.controls, bytes);
    } else {
        window.used += bytes;
    }
}

void Recorder::Flush(Buffer& buffer) {
    auto& open = *buffer.open;
    if (open.pending) {
        Control(buffer, open.block ? 0x18 : 0x20, 0x20);
        open.block = true;
        open.pending = false;
    }
}

Result Recorder::Append(Buffer& buffer, Command command, bool copy) {
    auto& open = *buffer.open;
    if (const auto* target = std::get_if<SetRenderTargets>(&command)) {
        open.list.images.insert(target->color.value.storage.pool);
        if (target->depth) {
            open.list.images.insert(target->depth->value.storage.pool);
        }
    } else if (const auto* clear = std::get_if<ClearTexture>(&command)) {
        open.list.images.insert(clear->image.value.image.storage.pool);
    } else if (const auto* transfer = std::get_if<CopyBufferImage>(&command)) {
        open.list.images.insert(transfer->image.value.image.storage.pool);
    } else if (const auto* images = std::get_if<CopyImages>(&command)) {
        open.list.images.insert(images->source.value.image.storage.pool);
        open.list.images.insert(images->destination.value.image.storage.pool);
    }
    const Cost cost = std::visit([](const auto& value) { return Count(value); }, command);
    if (!copy && cost.control) {
        Flush(buffer);
        open.block = false;
        Control(buffer, cost.control);
    }

    auto& window = buffer.command;
    if (!open.refill && cost.command > window.Free() && window.callback) {
        Ask(buffer, Event::Command, cost.command);
    }
    if (open.refill) {
        if (cost.command && (window.callback || cost.command <= window.Free())) {
            open.pending = true;
        }
        open.refill->entries.emplace_back(std::move(command));
        return 0;
    }
    return Store(buffer, std::move(command), cost.command);
}

Result Recorder::Store(Buffer& buffer, Command command, u64 size) {
    auto& open = *buffer.open;
    auto& window = buffer.command;
    const bool counted = size && size <= window.Free();
    const u64 address = window.range.address + window.used;
    std::span<std::byte> bytes;
    if (counted) {
        bytes = memory_.View({address, size});
        if (bytes.empty()) {
            return std::unexpected(Error::InvalidMemory);
        }
        Charge(window, open.list.commands, size);
        if (!open.refill) {
            open.pending = true;
        }
    }

    if (!open.spilled && counted && address % 8 == 0) {
        const auto store = [&](Function function, auto value, std::span<const std::byte> data = {}) {
            std::ranges::fill(bytes, std::byte{});
            const Header header{static_cast<u32>(function), static_cast<u32>(size)};
            std::memcpy(bytes.data(), &header, sizeof(header));
            std::memcpy(bytes.data() + sizeof(header), &value, sizeof(value));
            std::ranges::copy(data, bytes.data() + sizeof(header) + sizeof(value));
            open.list.records.emplace_back(GuestRecord{function, {address, size}});
            return Result{0};
        };
        if (auto* draw = std::get_if<DrawArrays>(&command)) {
            return store(Function::CommandBufferDrawArrays, *draw);
        }
        if (auto* draw = std::get_if<DrawElementsBaseVertex>(&command)) {
            return store(Function::CommandBufferDrawElementsBaseVertex, *draw);
        }
        if (auto* draw = std::get_if<DrawArraysInstanced>(&command)) {
            return store(Function::CommandBufferDrawArraysInstanced, *draw);
        }
        if (auto* draw = std::get_if<DrawElementsInstanced>(&command)) {
            return store(Function::CommandBufferDrawElementsInstanced, *draw);
        }
        if (auto* draw = std::get_if<DrawTexture>(&command)) {
            return store(Function::CommandBufferDrawTexture, *draw);
        }
        if (auto* dispatch = std::get_if<DispatchCompute>(&command)) {
            return store(Function::CommandBufferDispatchCompute, *dispatch);
        }
        if (auto* update = std::get_if<UpdateUniform>(&command)) {
            return store(Function::CommandBufferUpdateUniformBuffer,
                         std::array<u64, 2>{update->destination, update->data.size()}, update->data);
        }
    }
    if (!std::holds_alternative<ResolveDepthBuffer>(command) &&
        !std::holds_alternative<ZCullTransfer>(command)) {
        open.spilled = true;
    }
    open.list.records.emplace_back(std::move(command));
    return 0;
}

Result Recorder::End(Buffer& buffer) {
    Flush(buffer);
    Control(buffer, 8);
    if (auto& work = buffer.open->refill) {
        work->closing = true;
        return 0;
    }
    return Close(buffer);
}

Result Recorder::ResumeRecording(u64 address) {
    const auto it = buffers_.find(address);
    if (it == buffers_.end() || memory_.Read<u64>(address) != it->second.id) {
        return std::unexpected(Error::InvalidObject);
    }
    auto& buffer = it->second;
    if (!buffer.open || !buffer.open->refill || buffer.open->overwritten) {
        return std::unexpected(Error::InvalidState);
    }
    auto& work = *buffer.open->refill;
    const auto start = work.next;
    for (; work.next < work.entries.size(); ++work.next) {
        auto& entry = work.entries[work.next];
        if (const auto* control = std::get_if<ControlEntry>(&entry)) {
            if (buffer.control.callback && buffer.control.Free() < control->need) {
                if (work.next == start) {
                    return std::unexpected(Error::InvalidMemory);
                }
                Ask(buffer, Event::Control, control->need);
                return 0;
            }
            ChargeControl(buffer, control->bytes);
        } else {
            auto& command = std::get<Command>(entry);
            const auto size = std::visit([](const auto& value) { return Count(value).command; }, command);
            if (size > buffer.command.Free() && buffer.command.callback) {
                if (work.next == start) {
                    return std::unexpected(Error::InvalidMemory);
                }
                Ask(buffer, Event::Command, size);
                return 0;
            }
            if (auto result = Store(buffer, std::move(command), size); !result) {
                return result;
            }
        }
    }
    const bool closing = work.closing;
    buffer.open->refill.reset();
    buffer.open->started = true;
    return closing ? Close(buffer) : Result{0};
}

Result Recorder::Close(Buffer& buffer) {
    auto& open = *buffer.open;
    if (open.spilled && open.list.commands.empty() && buffer.command.Free() >= 4) {
        buffer.command.used += 4;
    }
    if (open.overwritten) {
        buffer.open.reset();
        return std::unexpected(Error::InvalidMemory);
    }
    const Handle handle{next_handle_++};
    for (const auto* ranges : {&open.list.commands, &open.list.controls}) {
        for (const auto& range : *ranges) {
            occupied_.emplace(range.address, Reservation{range.address + range.size, handle});
        }
    }
    lists_.emplace(handle, std::move(open.list));
    buffer.open.reset();
    return static_cast<u64>(handle);
}

std::expected<std::vector<Command>, Error> Recorder::Snapshot(Handle handle) const {
    constexpr auto max = std::numeric_limits<std::size_t>::max();
    SnapshotBudget remaining{max, max};
    return Snapshot(handle, remaining);
}

std::expected<std::vector<Command>, Error> Recorder::Snapshot(Handle handle,
                                                              SnapshotBudget& remaining) const {
    const auto it = lists_.find(handle);
    if (it == lists_.end()) {
        return std::unexpected(Error::InvalidHandle);
    }
    auto budget = remaining;
    if (!budget.Charge(it->second.records.size(), 0)) {
        return std::unexpected(Error::LimitExceeded);
    }
    std::vector<Command> commands;
    commands.reserve(it->second.records.size());
    for (const auto& record : it->second.records) {
        if (const auto* spill = std::get_if<Command>(&record)) {
            std::size_t bytes{};
            if (const auto* update = std::get_if<UpdateUniform>(spill)) {
                bytes = update->data.size();
            } else if (const auto* bind = std::get_if<BindAttributes>(spill)) {
                bytes = bind->attributes.size() * sizeof(Attribute);
            } else if (const auto* streams = std::get_if<BindStreams>(spill)) {
                bytes = streams->streams.size() * sizeof(StreamLayout);
            } else if (const auto* buffers = std::get_if<BindVertexBuffers>(spill)) {
                bytes = buffers->ranges.size() * sizeof(VertexRange);
            } else if (const auto* textures = std::get_if<BindTextures>(spill)) {
                bytes = textures->handles.size() * sizeof(u64);
            }
            if (!budget.Charge(0, bytes)) {
                return std::unexpected(Error::LimitExceeded);
            }
            commands.push_back(*spill);
            continue;
        }
        const auto [function, bytes] = std::get<GuestRecord>(record);
        const auto data = memory_.ReadBytes(bytes);
        if (data.empty()) {
            return std::unexpected(Error::InvalidMemory);
        }
        Header header;
        std::memcpy(&header, data.data(), sizeof(header));
        if (header.function != static_cast<u32>(function) || header.size != bytes.size) {
            return std::unexpected(Error::InvalidMemory);
        }
        const auto payload = [&]<class T>(T value) {
            std::memcpy(&value, data.data() + sizeof(Header), sizeof(T));
            return value;
        };
        switch (function) {
        case Function::CommandBufferDrawArrays:
            commands.emplace_back(payload(DrawArrays{}));
            break;
        case Function::CommandBufferDrawElementsBaseVertex:
            commands.emplace_back(payload(DrawElementsBaseVertex{}));
            break;
        case Function::CommandBufferDrawArraysInstanced:
            commands.emplace_back(payload(DrawArraysInstanced{}));
            break;
        case Function::CommandBufferDrawElementsInstanced:
            commands.emplace_back(payload(DrawElementsInstanced{}));
            break;
        case Function::CommandBufferDrawTexture:
            commands.emplace_back(payload(DrawTexture{}));
            break;
        case Function::CommandBufferDispatchCompute:
            commands.emplace_back(payload(DispatchCompute{}));
            break;
        case Function::CommandBufferUpdateUniformBuffer: {
            const auto [destination, size] = payload(std::array<u64, 2>{});
            if (size > bytes.size - 36 || ((size + 3) & ~u64{3}) != bytes.size - 36) {
                return std::unexpected(Error::InvalidMemory);
            }
            if (!budget.Charge(0, size)) {
                return std::unexpected(Error::LimitExceeded);
            }
            const auto bytes_to_copy = data.subspan(sizeof(Header) + 16, size);
            commands.emplace_back(UpdateUniform{destination, {bytes_to_copy.begin(), bytes_to_copy.end()}});
            break;
        }
        default:
            return std::unexpected(Error::InvalidMemory);
        }
    }
    remaining = budget;
    return commands;
}

Result Recorder::Lists(Buffer& buffer, u64 address, i32 count, bool copy) {
    if (count < 0) {
        return std::unexpected(Error::InvalidMemory);
    }
    SnapshotBudget budget{1 << 18, 64 << 20};
    if (!budget.Charge(static_cast<u32>(count), 0)) {
        return std::unexpected(Error::LimitExceeded);
    }
    const auto handles = memory_.ReadBytes({address, static_cast<u64>(count) * sizeof(Handle)});
    if (count && handles.empty()) {
        return std::unexpected(Error::InvalidMemory);
    }
    std::vector<Command> commands;
    for (i32 i = 0; i < count; ++i) {
        Handle handle;
        std::memcpy(&handle, handles.data() + static_cast<u64>(i) * sizeof(Handle), sizeof(handle));
        if (copy) {
            auto source = Snapshot(handle, budget);
            if (!source) {
                return std::unexpected(source.error());
            }
            std::ranges::move(*source, std::back_inserter(commands));
        } else if (lists_.contains(handle)) {
            commands.emplace_back(Call{handle});
        } else {
            return std::unexpected(Error::InvalidHandle);
        }
    }
    if (!copy) {
        Flush(buffer);
    }
    for (auto& command : commands) {
        if (!copy) {
            Control(buffer, buffer.open->block ? 0x18 : 0x20);
            buffer.open->block = true;
        }
        if (auto result = Append(buffer, std::move(command), copy); !result) {
            return result;
        }
    }
    return 0;
}

} // namespace lichii::gpu::nvn
