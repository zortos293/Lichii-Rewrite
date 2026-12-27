// Copyright 2017-2018 libnx Authors
// Switch IGraphicBufferProducer parcels: libnx dbcc1beafc6b47b5, nx/source/display/buffer_producer.c.
// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-FileCopyrightText: Copyright 2014 The Android Open Source Project
// GetBufferHistory behaviour: MaranBr, Lichii 13f11ebf49fdf239, nvnflinger/buffer_queue_producer.cpp.
#include "os/service/vi/producer.hpp"

#include "base/unimplemented.hpp"
#include "os/service/vi/vi.results.hpp"

namespace lichii::os::service::vi {
namespace {

using result::vi::kOperationFailed;
constexpr u32 kCpu = 2;
constexpr u32 kBadValue = static_cast<u32>(-22);
constexpr u32 kWouldBlock = static_cast<u32>(-11);
constexpr u32 kFenceSize = 36;
constexpr u32 kBufferWords = sizeof(GraphicBuffer) / sizeof(u32);
constexpr u32 kRequestBuffer = 1;
constexpr u32 kDequeueBuffer = 3;
constexpr u32 kQueueBuffer = 7;
constexpr u32 kCancelBuffer = 8;
constexpr u32 kConnect = 10;
constexpr u32 kDisconnect = 11;
constexpr u32 kSetPreallocatedBuffer = 14;
constexpr u32 kGetBufferHistory = 17;
constexpr u32 kMaxStride = 4096;
constexpr u32 kMaxRows = 2304;
constexpr u32 kQueueDepth = 3;

bool SupportedQueue(std::span<const u32> args) {
    if (args.size() != 24 || args[1] != 84 || args[2]) {
        return false;
    }
    if (args[15]) {
        Unimplemented("android::IGraphicBufferProducer::QueueBuffer::Fence");
        return false;
    }
    if (args[14] != 1 || std::ranges::any_of(args.subspan(3, 11), [](u32 word) { return word != 0; }) ||
        std::ranges::any_of(args.subspan(16), [](u32 word) { return word != 0; })) {
        Unimplemented("android::IGraphicBufferProducer::QueueBuffer::Options");
        return false;
    }
    return true;
}

struct Parcel {
    u32 payload, start, objects, end, policy, length;
    std::array<char16_t, 36> token;
    std::array<u32, 4 + kBufferWords> arguments;

    std::optional<std::span<const u32>> Read(std::span<const u8> bytes) {
        constexpr char16_t kToken[] = u"android.gui.IGraphicBufferProducer";
        constexpr u32 kPrefix = offsetof(Parcel, arguments);
        if (bytes.size() < kPrefix) {
            return std::nullopt;
        }
        std::memcpy(this, bytes.data(), std::min(bytes.size(), sizeof(Parcel)));
        if (start != 16 || objects || payload < kPrefix - 16 || payload > sizeof(Parcel) - 16 ||
            payload % 4 || end != 16 + payload || end > bytes.size() || policy != 0x100 ||
            length != std::size(kToken) - 1 || std::memcmp(token.data(), kToken, sizeof(kToken))) {
            return std::nullopt;
        }
        return std::span{arguments}.first((end - kPrefix) / 4);
    }
};

Result Reply(std::span<u8> output, std::span<const u32> words) {
    const auto size = static_cast<u32>(words.size_bytes());
    if (output.size() < 16 + size) {
        return kOperationFailed;
    }
    const std::array<u32, 4> header{size, 16, 0, 16 + size};
    std::memcpy(output.data(), header.data(), 16);
    if (!words.empty()) {
        std::memcpy(output.data() + 16, words.data(), size);
    }
    return kSuccess;
}

i64 Now() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
}

} // namespace

bool GraphicBuffer::Valid() const {
    constexpr u32 kProtected = 0x4000;
    if (magic != 0x47424652 || fds || ints != kBufferWords - 10 || native_magic != 0xdaffcaff || !id ||
        planes != 1 || !width || !height || plane_width != width || plane_height != height || format != 1 ||
        native_format != format || extended_format != format || native_usage != usage ||
        (usage & kProtected) || compression != std::array<u32, 6>{} || stride != native_stride ||
        stride < width || static_cast<u64>(stride) * 4 != pitch || pitch % 64 || color_low != 0x532120 ||
        color_high != 1 || layout != 3 || kind != 0xfe || block_height_log2 > 5 || scan || second_field ||
        flags_low || flags_high || size_high || size_low != size || offset % 512) {
        return false;
    }
    const u64 rows = 8ULL << block_height_log2;
    const u64 padded = (height + rows - 1) & ~(rows - 1);
    return stride <= kMaxStride && padded <= kMaxRows && padded * pitch == size;
}

bool Producer::Configure(Process& client, nv::Directory& maps, std::span<const u32> args) {
    if (args.size() < 2 || args[0] >= 64) {
        return false;
    }
    const auto found = slots_.find(args[0]);
    if (found != slots_.end() && found->second.Busy()) {
        return false;
    }
    if (!args[1]) {
        return args.size() == 2 && slots_.erase(args[0]) != 0;
    }
    if (args[1] != 1 || args.size() != 4 + kBufferWords || args[2] != sizeof(GraphicBuffer) || args[3]) {
        return false;
    }
    GraphicBuffer buffer;
    std::memcpy(&buffer, &args[4], sizeof(buffer));
    if (!buffer.Valid()) {
        return false;
    }
    const auto address = buffer.Address(maps, client);
    if (!address) {
        return false;
    }
    for (const auto& [index, slot] : slots_) {
        if (index != args[0] && *address < slot.address + slot.buffer.size &&
            slot.address < *address + buffer.size) {
            return false;
        }
    }
    slots_.insert_or_assign(args[0], Slot{buffer, *address});
    return true;
}

void Producer::UpdateAvailability(Process& client, nv::Directory& maps) {
    for (const auto& [index, slot] : slots_) {
        if (!slot.Busy() && slot.buffer.Address(maps, client)) {
            available->Signal();
            return;
        }
    }
    available->Clear();
}

Result Producer::Dequeue(Process& client, nv::Directory& maps, std::span<const u32> args,
                         std::span<u8> output) {
    if (args.size() != 5 || args[0] > 1) {
        return kOperationFailed;
    }
    bool busy = false;
    for (auto& [index, slot] : slots_) {
        const auto& buffer = slot.buffer;
        if (buffer.width != args[1] || buffer.height != args[2] || buffer.format != args[3] ||
            (buffer.usage & args[4]) != args[4] || !buffer.Address(maps, client)) {
            continue;
        }
        if (slot.Busy()) {
            busy = true;
            continue;
        }
        const auto result = Reply(output, std::array<u32, 14>{index, 1, kFenceSize});
        if (result.Ok()) {
            slot.dequeued = true;
            UpdateAvailability(client, maps);
        }
        return result;
    }
    UpdateAvailability(client, maps);
    if (busy && args[0]) {
        return Reply(output, std::array{0xffffffffu, 0u, kWouldBlock});
    }
    return kOperationFailed;
}

Result Producer::History(i32 request, std::span<u8> output) const {
    if (request <= 0) {
        return Reply(output, std::array{kBadValue, 0u, 0u});
    }
    constexpr u32 kWords = sizeof(Entry) / sizeof(u32);
    const auto count = static_cast<u32>(std::min<u64>({sequence_, kHistorySize, static_cast<u32>(request)}));
    std::array<u32, 3 + kHistorySize * kWords> words{0, count};
    for (u32 i = 0; i < count; ++i) {
        const auto& entry = history_[(sequence_ - i) % kHistorySize];
        std::memcpy(&words[2 + i * kWords], &entry, sizeof(entry));
    }
    return Reply(output, std::span{words}.first(3 + count * kWords));
}

void Producer::Acquire(const Framebuffer& frame) {
    const auto number = slots_.at(frame.slot).number;
    auto& entry = history_[number % kHistorySize];
    if (entry.number == number) {
        entry.state = State::Acquired;
    }
}

bool Producer::Release(Process& client, nv::Directory& maps, const Framebuffer& frame, bool presented) {
    const auto found = slots_.find(frame.slot);
    if (found == slots_.end() || found->second.frame.get() != &frame) {
        return false;
    }
    auto& slot = found->second;
    auto& entry = history_[slot.number % kHistorySize];
    if (entry.number == slot.number) {
        entry.state = State::Free;
        if (presented) {
            entry.presented = Now();
        }
    }
    slot.frame.reset();
    UpdateAvailability(client, maps);
    return true;
}

Result Producer::Transact(Process& client, nv::Directory& maps, u32 code, std::span<const u8> input,
                          std::span<u8> output, i32 binder, std::optional<FrameQueue>& queue) {
    Parcel parcel;
    const auto arguments = parcel.Read(input);
    if (!arguments || output.size() < 16) {
        return kOperationFailed;
    }
    const auto args = *arguments;
    if (code == kConnect) {
        if (args.size() != 3 || output.size() < 36) {
            return kOperationFailed;
        }
        const bool valid = !args[0] && args[1] && args[1] <= 4 && !api_;
        if (valid) {
            api_ = args[1];
        }
        return Reply(output, std::array{kWidth, kHeight, 0u, 0u, valid ? 0u : kBadValue});
    }
    if (code == kDisconnect) {
        if (args.size() != 1 || output.size() < 20) {
            return kOperationFailed;
        }
        if (!api_ || api_ != args[0]) {
            return Reply(output, std::array{kBadValue});
        }
        slots_.clear();
        history_ = {};
        sequence_ = 0;
        api_ = 0;
        available->Signal();
        return Reply(output, std::array{0u});
    }
    if (api_ != kCpu || args.empty()) {
        return kOperationFailed;
    }
    switch (code) {
    case kGetBufferHistory:
        return args.size() == 1 ? History(static_cast<i32>(args[0]), output) : kOperationFailed;
    case kSetPreallocatedBuffer:
        if (!Configure(client, maps, args)) {
            return kOperationFailed;
        }
        UpdateAvailability(client, maps);
        return Reply(output, std::array<u32, 0>{});
    case kDequeueBuffer:
        return Dequeue(client, maps, args, output);
    case kCancelBuffer:
    case kRequestBuffer:
    case kQueueBuffer: {
        const auto found = slots_.find(args[0]);
        if (found == slots_.end() || !found->second.dequeued) {
            return kOperationFailed;
        }
        auto& slot = found->second;
        if (code == kCancelBuffer) {
            if (args.size() != 12 || args[1] != kFenceSize || args[2]) {
                return kOperationFailed;
            }
            if (args[3]) {
                Unimplemented("android::IGraphicBufferProducer::CancelBuffer::Fence");
                return kOperationFailed;
            }
            slot.dequeued = false;
            UpdateAvailability(client, maps);
            return Reply(output, std::array<u32, 0>{});
        }
        if (code == kQueueBuffer) {
            if (!slot.requested || output.size() < 36 || !SupportedQueue(args)) {
                return kOperationFailed;
            }
            if (!queue) {
                Unimplemented("android::IGraphicBufferProducer::QueueBuffer");
                return kOperationFailed;
            }
            std::erase_if(*queue, [](const auto& frame) { return frame.expired(); });
            if (queue->size() >= kQueueDepth) {
                return kOperationFailed;
            }
            const auto& b = slot.buffer;
            auto bytes = nv::Snapshot(maps, client, b.id, b.offset, b.size);
            if (bytes.empty()) {
                return kOperationFailed;
            }
            auto frame =
                std::make_shared<Framebuffer>(binder, args[0], b.width, b.height, b.stride, b.size / b.pitch,
                                              static_cast<u8>(b.block_height_log2), std::move(bytes));
            queue->push_back(frame);
            slot.frame = std::move(frame);
            slot.dequeued = false;
            slot.number = ++sequence_;
            history_[sequence_ % kHistorySize] = {sequence_, Now(), 0, State::Queued};
            const auto pending = std::ranges::count_if(
                *queue, [binder](const auto& entry) { return entry.lock()->binder == binder; });
            return Reply(output, std::array{kWidth, kHeight, 0u, static_cast<u32>(pending), 0u});
        }
        if (args.size() != 1 || !slot.buffer.Address(maps, client)) {
            return kOperationFailed;
        }
        std::array<u32, 4 + kBufferWords> reply{1, sizeof(GraphicBuffer), 0};
        std::memcpy(&reply[3], &slot.buffer, sizeof(GraphicBuffer));
        const auto result = Reply(output, reply);
        if (result.Ok()) {
            slot.requested = true;
        }
        return result;
    }
    default:
        Unimplemented("nns::hosbinder::IHOSBinderDriver::TransactParcel");
        return kOperationFailed;
    }
}

} // namespace lichii::os::service::vi
