// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-FileCopyrightText: Copyright 2014 The Android Open Source Project
// History layout and buffer states: Lichii 13f11ebf49fdf239, nvnflinger.
#pragma once

#include "os/service/nv/register.hpp"
#include "os/service/vi/register.hpp"

#include <deque>

namespace lichii::os::service::vi {

constexpr u32 kWidth = 1280;
constexpr u32 kHeight = 720;

struct GraphicBuffer {
    u32 magic, width, height, stride, format, usage, pid, refcount, fds, ints;
    u32 unknown, id, reserved, native_magic, native_pid, type, native_usage, native_format;
    u32 extended_format, native_stride, size, planes, padding;
    u32 plane_width, plane_height, color_low, color_high, layout, pitch, handle, offset;
    u32 kind, block_height_log2, scan, second_field, flags_low, flags_high, size_low, size_high;
    std::array<u32, 6> compression;
    std::array<u32, 46> unused;

    bool Valid() const;
    std::optional<u64> Address(nv::Directory& maps, Process& client) const {
        return nv::Resolve(maps, client, id, offset, size);
    }
};
static_assert(sizeof(GraphicBuffer) == 364);

using FrameQueue = std::deque<std::weak_ptr<const Framebuffer>>;

class Producer {
public:
    Result Transact(Process& client, nv::Directory& maps, u32 code, std::span<const u8> input,
                    std::span<u8> output, i32 binder, std::optional<FrameQueue>& queue);
    void Acquire(const Framebuffer& frame);
    bool Release(Process& client, nv::Directory& maps, const Framebuffer& frame, bool presented);
    bool HasBuffers() const { return !slots_.empty(); }
    Ref<Event> available = MakeRef<Event>();

private:
    enum class State : u32 { Free = 0, Queued = 2, Acquired = 3 };
    struct Entry {
        u64 number;
        i64 queued, presented;
        State state;
        u32 padding = 0;
    };
    static_assert(sizeof(Entry) == 32);

    struct Slot {
        GraphicBuffer buffer;
        u64 address;
        bool dequeued = false;
        bool requested = false;
        std::shared_ptr<const Framebuffer> frame{};
        u64 number = 0;
        bool Busy() const { return dequeued || frame; }
    };
    bool Configure(Process& client, nv::Directory& maps, std::span<const u32> args);
    Result Dequeue(Process& client, nv::Directory& maps, std::span<const u32> args, std::span<u8> output);
    Result History(i32 request, std::span<u8> output) const;
    void UpdateAvailability(Process& client, nv::Directory& maps);
    std::map<u32, Slot> slots_;
    static constexpr u32 kHistorySize = 8;
    std::array<Entry, kHistorySize> history_{};
    u64 sequence_ = 0;
    u32 api_ = 0;
};

} // namespace lichii::os::service::vi
