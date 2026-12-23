// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// Ported from nxnative (MIT), Copyright (c) 2026 seedds: dm/gfx/nvn/hle_nvn.c
// NVN enum values: Copyright (c) 2020 h1k421 (MIT)
#include "gpu/nvn/guest/guest.hpp"

#include <algorithm>
#include <limits>

#include "base/unimplemented.hpp"
#include "gpu/nvn/api/bindings.hpp"
#include "gpu/nvn/recorder/return.hpp"

namespace lichii::gpu::nvn {
namespace {

constexpr u32 kRet = 0xd65f03c0;
constexpr u64 kStride = 2 * sizeof(u32);
constexpr u64 kDevice = 0x4e564e44;
constexpr u32 kHandleLimit = 1 << 18;
constexpr i32 kNoOpenGlInterop = 4;

enum class DeviceInfo : u32 {
    Major = 0,
    Minor = 1,
    ReservedTextureDescriptors = 0x11,
    ReservedSamplerDescriptors = 0x12,
    CommandAlignment = 0x13,
    ControlAlignment = 0x14,
    MinCommandSize = 0x15,
    MinControlSize = 0x16,
    ShaderCodePadding = 0x4e,
};

std::optional<u32> DeviceInteger(DeviceInfo item, u32 minor) {
    switch (item) {
    case DeviceInfo::Major:
        return 55;
    case DeviceInfo::Minor:
        return minor;
    case DeviceInfo::ReservedTextureDescriptors:
    case DeviceInfo::ReservedSamplerDescriptors:
        return 256;
    case DeviceInfo::CommandAlignment:
        return 4;
    case DeviceInfo::ControlAlignment:
        return 8;
    case DeviceInfo::MinCommandSize:
        return 512;
    case DeviceInfo::MinControlSize:
        return 256;
    case DeviceInfo::ShaderCodePadding:
        return 1024;
    }
    return {};
}

struct QueueBuilder {
    u64 device;
    i32 flags;
    i32 priority;
};

struct BufferBuilder {
    u64 device, pool{};
    i64 offset{};
    u64 size{};
    PoolId id{};
};
static_assert(sizeof(BufferBuilder) <= 0x28);

template <class Binding>
Outcome MappedAccess(Memory memory, GuestRange storage, i32 flags, const Binding& args, Frame<u64>& frame) {
    using enum Function;
    constexpr auto fn = Binding::kFunction;
    constexpr i32 kCpuNoAccess = 1;
    if constexpr (fn == MemoryPoolMap || fn == BufferMap) {
        if (flags & kCpuNoAccess) {
            ReturnA64<Binding>(frame.core[0], 0);
        } else if (memory.View(storage).empty()) {
            return std::unexpected(Error::InvalidMemory);
        } else {
            ReturnA64<Binding>(frame.core[0], storage.address);
        }
    } else {
        if ((flags & kCpuNoAccess) || args.offset < 0 || !args.size || args.size > storage.size ||
            static_cast<u64>(args.offset) > storage.size - args.size) {
            return std::unexpected(Error::InvalidMemory);
        }
        const GuestRange range{storage.address + static_cast<u64>(args.offset), args.size};
        constexpr bool flush = fn == MemoryPoolFlushMappedRange || fn == BufferFlushMappedRange;
        if (flush ? memory.View(range).empty() : memory.ReadBytes(range).empty()) {
            return std::unexpected(Error::InvalidMemory);
        }
    }
    return {};
}

std::string_view Name(Function fn) {
    return kNames[static_cast<u16>(fn)];
}

std::unexpected<Error> Unsupported(Function fn) {
    Unimplemented(Name(fn));
    return std::unexpected(Error::Unsupported);
}

} // namespace

std::span<const u32> Guest::Code() {
    static constexpr auto code = [] {
        std::array<u32, 2 * kNames.size()> words{};
        for (std::size_t i = 0; i < words.size(); i += 2) {
            words[i] = 0xd4000001 | (kSvc << 5);
            words[i + 1] = kRet;
        }
        return words;
    }();
    return code;
}

Guest::Guest(u64 code_base, u32 api55_minor, Memory memory, Renderer& renderer, Mappings& mappings,
             WindowSystem* display)
    : code_base_{code_base}, api55_minor_{api55_minor}, memory_{memory},
      recorder_{memory,
                {},
                [this](u64 address, u64 view) { return textures_.Surface(address, view); },
                [this](u64 address) { return FindSync(address); }},
      resources_{mappings}, replay_{renderer, resources_}, display_(display) {}

u64 Guest::Address(Function fn) const {
    if (!code_base_ || code_base_ % 4 || code_base_ > std::numeric_limits<u64>::max() - Code().size_bytes()) {
        return 0;
    }
    return code_base_ + kStride * static_cast<u16>(fn);
}

u64 Guest::Bootstrap() const {
    return Address(Function::BootstrapLoader);
}

std::optional<Function> Guest::Trap(u64 next_pc, u32 svc) const {
    if (svc != kSvc || !Bootstrap() || next_pc < code_base_ + 4) {
        return {};
    }
    const auto offset = next_pc - code_base_ - 4;
    if (offset % kStride || offset >= Code().size_bytes()) {
        return {};
    }
    return static_cast<Function>(offset / kStride);
}

Result Guest::Lookup(u64 name) const {
    std::array<char, 128> buffer{};
    for (std::size_t i = 0; i < buffer.size(); ++i) {
        const auto byte = memory_.Read<char>(name + i);
        if (!byte) {
            return std::unexpected(Error::InvalidMemory);
        }
        if (!*byte) {
            const auto fn = Resolve({buffer.data(), i});
            if (!fn) {
                return std::unexpected(Error::UnknownFunction);
            }
            if (auto address = Address(*fn)) {
                return address;
            }
            return std::unexpected(Error::InvalidState);
        }
        buffer[i] = *byte;
    }
    return std::unexpected(Error::InvalidMemory);
}

bool Guest::Device(u64 address) const {
    return address && address == device_.address && memory_.Read<u64>(address) == kDevice;
}

Guest::Queue* Guest::FindQueue(u64 address) {
    const auto it = queues_.find(address);
    if (it == queues_.end() || memory_.Read<QueueId>(address) != it->second.id) {
        return nullptr;
    }
    return &it->second;
}

Sync* Guest::FindSync(u64 address) {
    const auto it = syncs_.find(address);
    if (it == syncs_.end() || memory_.Read<u64>(address) != it->second.id) {
        return nullptr;
    }
    return &it->second;
}

Result Guest::Submit(Queue& queue, std::span<const Handle> handles, Inputs inputs) {
    const auto result = replay_.Submit(queue.id, recorder_, handles, inputs);
    if (!result) {
        switch (result.error()) {
        case ReplayError::InvalidHandle:
            return std::unexpected(Error::InvalidHandle);
        case ReplayError::InvalidMemory:
            return std::unexpected(Error::InvalidMemory);
        case ReplayError::LimitExceeded:
            return std::unexpected(Error::LimitExceeded);
        case ReplayError::MissingResource:
            return Unsupported(Function::QueueSubmitCommands);
        default:
            return std::unexpected(Error::InvalidState);
        }
    }
    queue.tail = *result;
    return 0;
}

std::expected<std::size_t, Error> Guest::Pump() {
    if (present_failed_) {
        return std::unexpected(Error::InvalidState);
    }
    if (resources_.Failed()) {
        return std::unexpected(Error::InvalidMemory);
    }
    try {
        return replay_.Pump();
    } catch (const MappedResources::MissingGeneration&) {
        return std::unexpected(Error::InvalidMemory);
    }
}

bool Guest::Complete(Submission submission) {
    if (present_failed_ || resources_.Failed() || !replay_.Complete(submission)) {
        return false;
    }
    if (window_ && window_->pending && window_->pending->queue == submission.queue &&
        window_->pending->id == submission.id) {
        present_failed_ = !Present();
    }
    return !present_failed_;
}

bool Guest::Resume(Wait wait, Frame<u64>& frame, bool expired) const {
    if (present_failed_ || resources_.Failed()) {
        return false;
    }
    const bool done = replay_.Finished(wait.target);
    if (!done && !(expired && wait.timeout_ns && *wait.timeout_ns <= std::numeric_limits<i64>::max())) {
        return false;
    }
    if (wait.timeout_ns) {
        frame.core[0] = done ? 1 : 2;
    }
    return true;
}

template <class Binding>
Outcome Guest::Execute(const Binding& args, Frame<u64>& frame, Inputs inputs) {
    using enum Function;
    constexpr auto fn = Binding::kFunction;
    const auto give = [&](u64 value) -> Outcome {
        ReturnA64<Binding>(frame.core[0], value);
        return {};
    };
    if constexpr (fn == BootstrapLoader || fn == DeviceGetProcAddress) {
        if constexpr (fn == DeviceGetProcAddress) {
            if (args.d.address && !Device(args.d.address)) {
                return std::unexpected(Error::InvalidObject);
            }
        }
        const auto address = Lookup(args.name.address);
        if (!address) {
            return std::unexpected(address.error());
        }
        return give(*address);
    } else if constexpr (fn == DeviceBuilderSetDefaults || fn == DeviceBuilderSetFlags) {
        i32 flags{};
        if constexpr (fn == DeviceBuilderSetFlags) {
            flags = args.flags;
        }
        if (!memory_.Write(args.b.address, flags)) {
            return std::unexpected(Error::InvalidMemory);
        }
    } else if constexpr (fn == DeviceBuilderGetFlags) {
        const auto flags = memory_.Read<i32>(args.b.address);
        if (!flags) {
            return std::unexpected(Error::InvalidMemory);
        }
        return give(static_cast<u32>(*flags));
    } else if constexpr (fn == DeviceInitialize) {
        const auto flags = memory_.Read<i32>(args.b.address);
        if (!flags) {
            return std::unexpected(Error::InvalidMemory);
        }
        if (*flags) {
            return Unsupported(fn);
        }
        if (device_.address) {
            return std::unexpected(Error::InvalidState);
        }
        if (!memory_.Write(args.d.address, kDevice)) {
            return std::unexpected(Error::InvalidMemory);
        }
        device_ = DeviceState{args.d.address};
        return give(1);
    } else if constexpr (fn == DeviceGetInteger) {
        if (args.d.address && !Device(args.d.address)) {
            return std::unexpected(Error::InvalidObject);
        }
        const auto value = DeviceInteger(static_cast<DeviceInfo>(args.what), api55_minor_);
        if (!value) {
            return Unsupported(fn);
        }
        if (!memory_.Write(args.out.address, *value)) {
            return std::unexpected(Error::InvalidMemory);
        }
    } else if constexpr (fn == DeviceApplyDeferredFinalizes || fn == DeviceSetIntermediateShaderCache) {
        if (!Device(args.d.address)) {
            return std::unexpected(Error::InvalidObject);
        }
    } else if constexpr (fn == DeviceGetWindowOriginMode || fn == DeviceGetDepthMode ||
                         fn == DeviceSetWindowOriginMode || fn == DeviceSetDepthMode) {
        if (!Device(args.d.address)) {
            return std::unexpected(Error::InvalidObject);
        }
        constexpr bool origin = fn == DeviceGetWindowOriginMode || fn == DeviceSetWindowOriginMode;
        auto& mode = origin ? device_.upper_left : device_.near_zero;
        if constexpr (fn == DeviceGetWindowOriginMode || fn == DeviceGetDepthMode) {
            return give(mode);
        } else {
            const auto value = static_cast<u32>(args.mode);
            if (value > 1) {
                return Unsupported(fn);
            }
            mode = value != 0;
        }
    } else if constexpr (fn == DeviceRegisterFastClearColor || fn == DeviceRegisterFastClearColori ||
                         fn == DeviceRegisterFastClearColorui || fn == DeviceRegisterFastClearDepth ||
                         fn == DeviceRegisterFastClearStencil) {
        if (!Device(args.d.address)) {
            return std::unexpected(Error::InvalidObject);
        }
        if constexpr (fn != DeviceRegisterFastClearDepth && fn != DeviceRegisterFastClearStencil) {
            constexpr u32 format = fn == DeviceRegisterFastClearColor    ? 0x25
                                   : fn == DeviceRegisterFastClearColori ? 0x28
                                                                         : 0x27;
            if (static_cast<u32>(args.format) != format) {
                return Unsupported(fn);
            }
            if (memory_.ReadBytes({args.color.address, 4 * sizeof(u32)}).empty()) {
                return std::unexpected(Error::InvalidMemory);
            }
        }
        return give(1);
    } else if constexpr (fn == DeviceFinalize) {
        if (!Device(args.d.address) || !queues_.empty() || !syncs_.empty() || !resources_.Empty() ||
            !textures_.Empty() || !buffers_.empty() || recorder_.HasBuffers() || window_) {
            return std::unexpected(Error::InvalidState);
        }
        if (!memory_.Write(device_.address, u64{})) {
            return std::unexpected(Error::InvalidMemory);
        }
        recorder_.RetireLists();
        device_ = {};
    } else if constexpr (fn == QueueBuilderSetDevice) {
        if (!Device(args.d.address)) {
            return std::unexpected(Error::InvalidObject);
        }
        if (!memory_.Write(args.b.address, args.d.address)) {
            return std::unexpected(Error::InvalidMemory);
        }
    } else if constexpr (fn == QueueBuilderSetDefaults) {
        const auto device = memory_.Read<u64>(args.b.address);
        if (!device || !memory_.Write(args.b.address, QueueBuilder{*device, 0, 100})) {
            return std::unexpected(Error::InvalidMemory);
        }
    } else if constexpr (fn == QueueBuilderGetDevice || fn == QueueBuilderGetFlags ||
                         fn == QueueBuilderGetQueuePriority || fn == QueueBuilderSetFlags ||
                         fn == QueueInitialize) {
        auto builder = memory_.Read<QueueBuilder>(args.b.address);
        if (!builder) {
            return std::unexpected(Error::InvalidMemory);
        }
        if constexpr (fn == QueueBuilderGetDevice) {
            return give(builder->device);
        } else if constexpr (fn == QueueBuilderGetFlags) {
            return give(static_cast<u32>(builder->flags));
        } else if constexpr (fn == QueueBuilderGetQueuePriority) {
            return give(static_cast<u32>(builder->priority));
        } else if constexpr (fn == QueueBuilderSetFlags) {
            builder->flags = args.flags;
            if (!memory_.Write(args.b.address, *builder)) {
                return std::unexpected(Error::InvalidMemory);
            }
        } else {
            if (!Device(builder->device) || queues_.contains(args.q.address)) {
                return std::unexpected(Error::InvalidObject);
            }
            if (builder->flags) {
                return Unsupported(fn);
            }
            if (!next_queue_) {
                return std::unexpected(Error::LimitExceeded);
            }
            const QueueId id{next_queue_};
            if (!memory_.Write(args.q.address, id)) {
                return std::unexpected(Error::InvalidMemory);
            }
            if (!replay_.Open(id, SyncpointId{next_queue_++})) {
                return std::unexpected(Error::InvalidState);
            }
            queues_.emplace(args.q.address, Queue{id});
            return give(1);
        }
    } else if constexpr (fn == MemoryPoolInitialize) {
        const auto builder = memory_.Read<PoolBuilder>(args.b.address);
        if (!builder) {
            return std::unexpected(Error::InvalidMemory);
        }
        if (!Device(builder->device)) {
            return std::unexpected(Error::InvalidObject);
        }
        auto call = frame;
        if (const auto result = recorder_.InvokeA64(fn, call); !result) {
            return std::unexpected(result.error());
        }
        if (!call.core[0]) {
            return give(0);
        }
        const auto* pool = recorder_.FindPool(args.p.address);
        if (!pool || !resources_.Open(*pool)) {
            Frame<u64> cleanup{{args.p.address}};
            if (!recorder_.InvokeA64(MemoryPoolFinalize, cleanup)) {
                return std::unexpected(Error::InvalidState);
            }
            return Unsupported(fn);
        }
        return give(1);
    } else if constexpr (fn == MemoryPoolFinalize || fn == MemoryPoolGetBufferAddress ||
                         fn == MemoryPoolMap || fn == MemoryPoolFlushMappedRange ||
                         fn == MemoryPoolInvalidateMappedRange) {
        const auto* pool = recorder_.FindPool(args.p.address);
        if (!pool) {
            return std::unexpected(Error::InvalidObject);
        }
        const auto id = pool->id;
        if constexpr (fn == MemoryPoolFinalize) {
            if (const auto result = recorder_.InvokeA64(fn, frame); !result) {
                return std::unexpected(result.error());
            }
            resources_.Close(id);
        } else if constexpr (fn == MemoryPoolGetBufferAddress) {
            const auto gpu = resources_.Address(id);
            if (!gpu) {
                return std::unexpected(Error::InvalidObject);
            }
            return give(*gpu);
        } else {
            return MappedAccess(memory_, pool->description.storage, pool->description.flags, args, frame);
        }
    } else if constexpr (fn == BufferBuilderSetDefaults || fn == BufferBuilderSetDevice ||
                         fn == BufferBuilderSetStorage || fn == BufferBuilderGetDevice ||
                         fn == BufferBuilderGetMemoryPool || fn == BufferBuilderGetMemoryOffset ||
                         fn == BufferBuilderGetSize || fn == BufferInitialize) {
        auto builder = memory_.Read<BufferBuilder>(args.b.address);
        if (!builder) {
            return std::unexpected(Error::InvalidMemory);
        }
        if constexpr (fn == BufferBuilderSetDefaults) {
            *builder = BufferBuilder{builder->device};
        } else if constexpr (fn == BufferBuilderSetDevice) {
            if (!Device(args.d.address)) {
                return std::unexpected(Error::InvalidObject);
            }
            builder->device = args.d.address;
        } else if constexpr (fn == BufferBuilderSetStorage) {
            const auto* pool = recorder_.FindPool(args.pool.address);
            if (!pool) {
                return std::unexpected(Error::InvalidObject);
            }
            *builder = {builder->device, args.pool.address, args.offset, args.size, pool->id};
        } else if constexpr (fn == BufferBuilderGetDevice) {
            return give(builder->device);
        } else if constexpr (fn == BufferBuilderGetMemoryPool) {
            return give(builder->pool);
        } else if constexpr (fn == BufferBuilderGetMemoryOffset) {
            return give(static_cast<u64>(builder->offset));
        } else if constexpr (fn == BufferBuilderGetSize) {
            return give(builder->size);
        } else {
            const auto* pool = recorder_.FindPool(builder->pool);
            if (!Device(builder->device) || !pool || pool->description.device != builder->device ||
                pool->id != builder->id || buffers_.contains(args.buf.address)) {
                return std::unexpected(Error::InvalidObject);
            }
            const auto base = resources_.Address(pool->id);
            if (!base || !builder->size || !pool->Slice(builder->offset, builder->size)) {
                return std::unexpected(Error::InvalidMemory);
            }
            const auto offset = static_cast<u64>(builder->offset);
            auto storage = resources_.Buffer(*base + offset, builder->size);
            if (!storage || storage->value.pool != pool->id || storage->value.offset != offset ||
                storage->value.size != builder->size) {
                return std::unexpected(Error::InvalidMemory);
            }
            if (!next_buffer_) {
                return std::unexpected(Error::LimitExceeded);
            }
            if (!memory_.Write(args.buf.address, next_buffer_)) {
                return std::unexpected(Error::InvalidMemory);
            }
            buffers_.emplace(args.buf.address, Buffer{next_buffer_++, builder->pool, std::move(*storage)});
            return give(1);
        }
        if (!memory_.Write(args.b.address, *builder)) {
            return std::unexpected(Error::InvalidMemory);
        }
    } else if constexpr (fn == BufferFinalize || fn == BufferGetMemoryPool || fn == BufferGetMemoryOffset ||
                         fn == BufferGetSize || fn == BufferGetAddress || fn == BufferMap ||
                         fn == BufferFlushMappedRange || fn == BufferInvalidateMappedRange) {
        const auto it = buffers_.find(args.buf.address);
        if (it == buffers_.end() || memory_.Read<u64>(args.buf.address) != it->second.serial) {
            return std::unexpected(Error::InvalidObject);
        }
        if constexpr (fn == BufferFinalize) {
            if (!memory_.Write(args.buf.address, u64{})) {
                return std::unexpected(Error::InvalidMemory);
            }
            buffers_.erase(it);
        } else {
            const auto& buffer = it->second;
            const auto& range = buffer.storage.value;
            const auto* pool = recorder_.FindPool(buffer.pool);
            if (!pool || pool->id != range.pool || !Device(pool->description.device)) {
                return std::unexpected(Error::InvalidObject);
            }
            if constexpr (fn == BufferGetMemoryPool) {
                return give(buffer.pool);
            } else if constexpr (fn == BufferGetMemoryOffset) {
                return give(range.offset);
            } else if constexpr (fn == BufferGetSize) {
                return give(range.size);
            } else if constexpr (fn == BufferGetAddress) {
                const auto base = resources_.Address(pool->id);
                if (!base) {
                    return std::unexpected(Error::InvalidObject);
                }
                return give(*base + range.offset);
            } else {
                const GuestRange storage{pool->description.storage.address + range.offset, range.size};
                return MappedAccess(memory_, storage, pool->description.flags, args, frame);
            }
        }
    } else if constexpr (fn == TextureInitialize) {
        const auto builder = memory_.Read<TextureBuilder>(args.b.address);
        if (!builder) {
            return std::unexpected(Error::InvalidMemory);
        }
        const auto* pool = recorder_.FindPool(builder->pool);
        if (!Device(builder->device) || !pool) {
            return std::unexpected(Error::InvalidObject);
        }
        const auto base = resources_.Address(pool->id);
        if (!base) {
            return std::unexpected(Error::InvalidObject);
        }
        const auto result = textures_.Initialize(args.t.address, *builder, *pool, *base, resources_);
        if (!result) {
            if (result.error() == Error::Unsupported) {
                return Unsupported(fn);
            }
            return std::unexpected(result.error());
        }
        return give(*result);
    } else if constexpr (fn == SyncInitializeFromFencedGLSync) {
        if (!Device(args.d.address) || syncs_.contains(args.s.address)) {
            return std::unexpected(Error::InvalidObject);
        }
        if (args.status.address && !memory_.Write(args.status.address, kNoOpenGlInterop)) {
            return std::unexpected(Error::InvalidMemory);
        }
        return give(0);
    } else if constexpr (fn == SyncCreateGLSync) {
        if (!FindSync(args.s.address)) {
            return std::unexpected(Error::InvalidObject);
        }
        return give(kNoOpenGlInterop);
    } else if constexpr (fn == SyncInitialize) {
        if (!Device(args.d.address) || syncs_.contains(args.s.address)) {
            return std::unexpected(Error::InvalidObject);
        }
        if (!memory_.Write(args.s.address, next_sync_)) {
            return std::unexpected(Error::InvalidMemory);
        }
        syncs_.emplace(args.s.address, Sync{next_sync_++, {}});
        return give(1);
    } else if constexpr (fn == SyncFinalize) {
        if (!FindSync(args.s.address)) {
            return std::unexpected(Error::InvalidObject);
        }
        if (!memory_.Write(args.s.address, u64{})) {
            return std::unexpected(Error::InvalidMemory);
        }
        syncs_.erase(args.s.address);
    } else if constexpr (fn == SyncWait) {
        const auto* sync = FindSync(args.sync.address);
        if (!sync) {
            return std::unexpected(Error::InvalidObject);
        }
        if (std::holds_alternative<Sync::Available>(sync->fence)) {
            return give(0);
        }
        const auto* fence = std::get_if<Submission>(&sync->fence);
        if (!fence) {
            return give(3);
        }
        if (replay_.Finished(*fence)) {
            return give(0);
        }
        if (!args.timeout) {
            return give(2);
        }
        return Wait{*fence, args.timeout};
    } else {
        auto* queue = FindQueue(args.q.address);
        if (!queue) {
            return std::unexpected(Error::InvalidObject);
        }
        if constexpr (fn == QueueFinalize) {
            auto object = memory_.View({args.q.address, sizeof(QueueId)});
            if (object.empty()) {
                return std::unexpected(Error::InvalidMemory);
            }
            if (!replay_.Close(queue->id)) {
                return std::unexpected(Error::InvalidState);
            }
            std::ranges::fill(object, std::byte{});
            queues_.erase(args.q.address);
        } else if constexpr (fn == QueueSubmitCommands) {
            if (args.n < 0 || static_cast<u32>(args.n) > kHandleLimit) {
                return std::unexpected(Error::LimitExceeded);
            }
            const auto count = static_cast<u32>(args.n);
            const auto bytes = memory_.ReadBytes({args.handles.address, count * sizeof(Handle)});
            if (count && bytes.empty()) {
                return std::unexpected(Error::InvalidMemory);
            }
            std::vector<Handle> handles(count);
            if (count) {
                std::memcpy(handles.data(), bytes.data(), bytes.size());
            }
            if (auto result = Submit(*queue, handles, inputs); !result) {
                return std::unexpected(result.error());
            }
        } else if constexpr (fn == QueueFinish) {
            if (queue->tail && !replay_.Finished(*queue->tail)) {
                return Wait{*queue->tail, {}};
            }
        } else if constexpr (fn == QueueFlush) {
            if (const auto result = Pump(); !result) {
                return std::unexpected(result.error());
            }
        } else if constexpr (fn == QueueFenceSync || fn == QueueWaitSync) {
            auto* sync = FindSync(args.sync.address);
            if (!sync) {
                return std::unexpected(Error::InvalidObject);
            }
            if constexpr (fn == QueueFenceSync) {
                if (static_cast<i32>(args.condition) != 0 || args.flags) {
                    return Unsupported(fn);
                }
                if (!queue->tail) {
                    if (auto result = Submit(*queue, {}, {}); !result) {
                        return std::unexpected(result.error());
                    }
                }
                sync->fence = *queue->tail;
            } else {
                if (std::holds_alternative<Sync::Available>(sync->fence)) {
                    return give(1);
                }
                const auto* fence = std::get_if<Submission>(&sync->fence);
                if (!fence) {
                    return std::unexpected(Error::InvalidState);
                }
                if (auto result = Submit(*queue, {}, {.waits = {fence, 1}}); !result) {
                    return std::unexpected(result.error());
                }
                return give(1);
            }
        } else {
            static_assert(false, "NVN queue route has no handler");
        }
    }
    return {};
}

Outcome Guest::Invoke(Function fn, Frame<u64>& frame, Inputs inputs) {
    if (present_failed_) {
        return std::unexpected(Error::InvalidState);
    }
    if (resources_.Failed()) {
        return std::unexpected(Error::InvalidMemory);
    }
    const auto route = [&]<class Binding>(Binding args) -> Outcome {
        if (!Binding::Decode(frame, args)) {
            return std::unexpected(Error::ShortStack);
        }
        return Execute(args, frame, inputs);
    };
    using enum Function;
    switch (fn) {
    case BootstrapLoader:
        return route(a64::BootstrapLoader{});
    case DeviceGetProcAddress:
        return route(a64::DeviceGetProcAddress{});
    case DeviceBuilderSetDefaults:
        return route(a64::DeviceBuilderSetDefaults{});
    case DeviceBuilderSetFlags:
        return route(a64::DeviceBuilderSetFlags{});
    case DeviceBuilderGetFlags:
        return route(a64::DeviceBuilderGetFlags{});
    case DeviceInitialize:
        return route(a64::DeviceInitialize{});
    case DeviceGetInteger:
        return route(a64::DeviceGetInteger{});
    case DeviceApplyDeferredFinalizes:
        return route(a64::DeviceApplyDeferredFinalizes{});
    case DeviceSetIntermediateShaderCache:
        return route(a64::DeviceSetIntermediateShaderCache{});
    case DeviceSetWindowOriginMode:
        return route(a64::DeviceSetWindowOriginMode{});
    case DeviceGetWindowOriginMode:
        return route(a64::DeviceGetWindowOriginMode{});
    case DeviceSetDepthMode:
        return route(a64::DeviceSetDepthMode{});
    case DeviceGetDepthMode:
        return route(a64::DeviceGetDepthMode{});
    case DeviceRegisterFastClearColor:
        return route(a64::DeviceRegisterFastClearColor{});
    case DeviceRegisterFastClearColori:
        return route(a64::DeviceRegisterFastClearColori{});
    case DeviceRegisterFastClearColorui:
        return route(a64::DeviceRegisterFastClearColorui{});
    case DeviceRegisterFastClearDepth:
        return route(a64::DeviceRegisterFastClearDepth{});
    case DeviceRegisterFastClearStencil:
        return route(a64::DeviceRegisterFastClearStencil{});
    case DeviceFinalize:
        return route(a64::DeviceFinalize{});
    case MemoryPoolInitialize:
        return route(a64::MemoryPoolInitialize{});
    case MemoryPoolFinalize:
        return route(a64::MemoryPoolFinalize{});
    case MemoryPoolGetBufferAddress:
        return route(a64::MemoryPoolGetBufferAddress{});
    case MemoryPoolMap:
        return route(a64::MemoryPoolMap{});
    case MemoryPoolFlushMappedRange:
        return route(a64::MemoryPoolFlushMappedRange{});
    case MemoryPoolInvalidateMappedRange:
        return route(a64::MemoryPoolInvalidateMappedRange{});
    case BufferBuilderSetDevice:
        return route(a64::BufferBuilderSetDevice{});
    case BufferBuilderSetDefaults:
        return route(a64::BufferBuilderSetDefaults{});
    case BufferBuilderSetStorage:
        return route(a64::BufferBuilderSetStorage{});
    case BufferBuilderGetDevice:
        return route(a64::BufferBuilderGetDevice{});
    case BufferBuilderGetMemoryPool:
        return route(a64::BufferBuilderGetMemoryPool{});
    case BufferBuilderGetMemoryOffset:
        return route(a64::BufferBuilderGetMemoryOffset{});
    case BufferBuilderGetSize:
        return route(a64::BufferBuilderGetSize{});
    case BufferInitialize:
        return route(a64::BufferInitialize{});
    case BufferFinalize:
        return route(a64::BufferFinalize{});
    case BufferGetMemoryPool:
        return route(a64::BufferGetMemoryPool{});
    case BufferGetMemoryOffset:
        return route(a64::BufferGetMemoryOffset{});
    case BufferGetSize:
        return route(a64::BufferGetSize{});
    case BufferGetAddress:
        return route(a64::BufferGetAddress{});
    case BufferMap:
        return route(a64::BufferMap{});
    case BufferFlushMappedRange:
        return route(a64::BufferFlushMappedRange{});
    case BufferInvalidateMappedRange:
        return route(a64::BufferInvalidateMappedRange{});
    case TextureInitialize:
        return route(a64::TextureInitialize{});
    case QueueBuilderSetDevice:
        return route(a64::QueueBuilderSetDevice{});
    case QueueBuilderSetDefaults:
        return route(a64::QueueBuilderSetDefaults{});
    case QueueBuilderSetFlags:
        return route(a64::QueueBuilderSetFlags{});
    case QueueBuilderGetFlags:
        return route(a64::QueueBuilderGetFlags{});
    case QueueBuilderGetDevice:
        return route(a64::QueueBuilderGetDevice{});
    case QueueBuilderGetQueuePriority:
        return route(a64::QueueBuilderGetQueuePriority{});
    case QueueInitialize:
        return route(a64::QueueInitialize{});
    case QueueFinalize:
        return route(a64::QueueFinalize{});
    case QueueSubmitCommands:
        return route(a64::QueueSubmitCommands{});
    case QueueFlush:
        return route(a64::QueueFlush{});
    case QueueFinish:
        return route(a64::QueueFinish{});
    case QueueFenceSync:
        return route(a64::QueueFenceSync{});
    case QueueWaitSync:
        return route(a64::QueueWaitSync{});
    case SyncInitialize:
        return route(a64::SyncInitialize{});
    case SyncInitializeFromFencedGLSync:
        return route(a64::SyncInitializeFromFencedGLSync{});
    case SyncCreateGLSync:
        return route(a64::SyncCreateGLSync{});
    case SyncFinalize:
        return route(a64::SyncFinalize{});
    case SyncWait:
        return route(a64::SyncWait{});
    default:
        break;
    }
    if (static_cast<u16>(fn) >= kNames.size()) {
        return std::unexpected(Error::UnknownFunction);
    }
    if (Name(fn).starts_with("nvnWindow") || fn == QueueAcquireTexture || fn == QueuePresentTexture) {
        auto result = InvokeWindow(fn, frame);
        if (!result && result.error() == Error::Unsupported) {
            return Unsupported(fn);
        }
        return result;
    }
    if ((fn == CommandBufferInitialize || fn == MemoryPoolBuilderSetDevice ||
         fn == TextureBuilderSetDevice) &&
        !Device(frame.core[1])) {
        return std::unexpected(Error::InvalidObject);
    }
    if (fn == DeviceFinalizeCommandHandle && !Device(frame.core[0])) {
        return std::unexpected(Error::InvalidObject);
    }
    if (Name(fn).starts_with("nvnTexture")) {
        if (const auto result = textures_.Invoke(fn, frame, recorder_); !result) {
            if (result.error() == Error::Unsupported) {
                return Unsupported(fn);
            }
            return std::unexpected(result.error());
        }
        return {};
    }
    const auto result = recorder_.InvokeA64(fn, frame);
    if (!result) {
        return std::unexpected(result.error());
    }
    return {};
}

} // namespace lichii::gpu::nvn
