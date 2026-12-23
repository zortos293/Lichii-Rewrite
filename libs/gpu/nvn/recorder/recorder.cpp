// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// Ported from nxnative (MIT), Copyright (c) 2026 seedds: dm/gfx/nvn/hle_nvn.c
#include "gpu/nvn/recorder/recorder.hpp"

#include <algorithm>
#include <iterator>
#include <limits>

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
Cost Count(const DrawElementsBaseVertex&) {
    return {48};
}
Cost Count(const DispatchCompute&) {
    return {40, 0x10};
}
Cost Count(const Barrier&) {
    return {12};
}
Cost Count(const ClearDepthStencil&) {
    return {0};
}
Cost Count(const BindTexture& bind) {
    return bind.stage == kCompute ? Cost{0, 0x10} : Cost{20};
}
Cost Count(const BindBuffer& bind) {
    return bind.stage == kCompute ? Cost{0, 0x18} : Cost{20};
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

Result Recorder::AddCommand(Buffer& buffer, u64 pool, i64 offset, u64 size) {
    const auto* object = pools_.Find(pool);
    if (!object) {
        return std::unexpected(Error::InvalidObject);
    }
    const auto range = object->Slice(offset, size);
    if (!range) {
        return std::unexpected(Error::InvalidMemory);
    }
    buffer.command = {*range, 0, buffer.command.callback};
    buffer.pool = object->id;
    if (buffer.open && !buffer.open->list.records.empty()) {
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

void Recorder::Ask(Buffer& buffer, Event event, u64 minimum) {
    if (buffer.callback) {
        refilling_ = buffer.address;
        refill_({buffer.callback, buffer.address, buffer.data, event, minimum});
        refilling_.reset();
    }
}

void Recorder::Control(Buffer& buffer, u64 bytes, u64 need) {
    auto& window = buffer.control;
    if (!window.range.address) {
        return;
    }
    const auto required = kLink + std::max(bytes, need);
    if (window.callback && window.Free() < required) {
        Ask(buffer, Event::Control, 0x100);
        if (window.Free() < required) {
            return;
        }
    }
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
    const Cost cost = std::visit([](const auto& value) { return Count(value); }, command);
    if (!copy && cost.control) {
        Flush(buffer);
        open.block = false;
        Control(buffer, cost.control);
    }

    auto& window = buffer.command;
    if (cost.command > window.Free() && window.callback) {
        Ask(buffer, Event::Command, std::max<u64>(0x200, cost.command));
    }
    const bool counted = cost.command && cost.command <= window.Free();
    const u64 address = window.range.address + window.used;
    if (counted) {
        Charge(window, open.list.commands, cost.command);
        open.pending = true;
    }

    if (!open.spilled && counted && address % 8 == 0) {
        const auto store = [&](Function function, auto value, std::span<const std::byte> data = {}) {
            auto bytes = memory_.View({address, cost.command});
            std::ranges::fill(bytes, std::byte{});
            const Header header{static_cast<u32>(function), static_cast<u32>(cost.command)};
            std::memcpy(bytes.data(), &header, sizeof(header));
            std::memcpy(bytes.data() + sizeof(header), &value, sizeof(value));
            std::ranges::copy(data, bytes.data() + sizeof(header) + sizeof(value));
            open.list.records.emplace_back(GuestRecord{function, {address, cost.command}});
            return Result{0};
        };
        if (auto* draw = std::get_if<DrawArrays>(&command)) {
            return store(Function::CommandBufferDrawArrays, *draw);
        }
        if (auto* draw = std::get_if<DrawElementsBaseVertex>(&command)) {
            return store(Function::CommandBufferDrawElementsBaseVertex, *draw);
        }
        if (auto* dispatch = std::get_if<DispatchCompute>(&command)) {
            return store(Function::CommandBufferDispatchCompute, *dispatch);
        }
        if (auto* update = std::get_if<UpdateUniform>(&command)) {
            return store(Function::CommandBufferUpdateUniformBuffer,
                         std::array<u64, 2>{update->destination, update->data.size()}, update->data);
        }
    }
    open.spilled = true;
    open.list.records.emplace_back(std::move(command));
    return 0;
}

Result Recorder::End(Buffer& buffer) {
    Flush(buffer);
    Control(buffer, 8);
    auto& open = *buffer.open;
    if (!open.list.records.empty() && open.list.commands.empty() && buffer.command.Free() >= 4) {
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
            if (const auto* update = std::get_if<UpdateUniform>(spill);
                update && !budget.Charge(0, update->data.size())) {
                return std::unexpected(Error::LimitExceeded);
            }
            commands.push_back(*spill);
            continue;
        }
        const auto [function, bytes] = std::get<GuestRecord>(record);
        const auto header = memory_.Read<Header>(bytes.address);
        if (!header || header->function != static_cast<u32>(function) || header->size != bytes.size) {
            return std::unexpected(Error::InvalidMemory);
        }
        const auto payload = bytes.address + sizeof(Header);
        switch (function) {
        case Function::CommandBufferDrawArrays:
            commands.emplace_back(*memory_.Read<DrawArrays>(payload));
            break;
        case Function::CommandBufferDrawElementsBaseVertex:
            commands.emplace_back(*memory_.Read<DrawElementsBaseVertex>(payload));
            break;
        case Function::CommandBufferDispatchCompute:
            commands.emplace_back(*memory_.Read<DispatchCompute>(payload));
            break;
        case Function::CommandBufferUpdateUniformBuffer: {
            const auto [destination, size] = *memory_.Read<std::array<u64, 2>>(payload);
            if (size > bytes.size - 36 || ((size + 3) & ~u64{3}) != bytes.size - 36) {
                return std::unexpected(Error::InvalidMemory);
            }
            if (!budget.Charge(0, size)) {
                return std::unexpected(Error::LimitExceeded);
            }
            const auto data = memory_.View({payload + 16, size});
            commands.emplace_back(UpdateUniform{destination, {data.begin(), data.end()}});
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
    if (count < 0 || (count && memory_.View({address, static_cast<u64>(count) * sizeof(Handle)}).empty())) {
        return std::unexpected(Error::InvalidMemory);
    }
    std::vector<Command> commands;
    for (i32 i = 0; i < count; ++i) {
        const auto handle = *memory_.Read<Handle>(address + static_cast<u64>(i) * sizeof(Handle));
        if (copy) {
            auto source = Snapshot(handle);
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
        Append(buffer, std::move(command), copy);
    }
    return 0;
}

} // namespace lichii::gpu::nvn
