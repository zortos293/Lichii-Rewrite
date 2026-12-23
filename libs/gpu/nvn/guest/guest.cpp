// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// Ported from nxnative (MIT), Copyright (c) 2026 seedds: dm/gfx/nvn/hle_nvn.c
// NVN enum values: Copyright (c) 2020 h1k421 (MIT)
#include "gpu/nvn/guest/guest.hpp"

#include <algorithm>
#include <limits>

#include "base/unimplemented.hpp"
#include "gpu/nvn/api/bindings.hpp"
#include "gpu/nvn/guest/state.hpp"
#include "gpu/nvn/recorder/return.hpp"

namespace lichii::gpu::nvn {
namespace {

constexpr u32 kRet = 0xd65f03c0;
constexpr u64 kStride = 2 * sizeof(u32);
constexpr u64 kDevice = 0x4e564e44;
constexpr u32 kHandleLimit = 1 << 18;
constexpr i32 kNoOpenGlInterop = 4;
constexpr u32 kGpuNoError = 0;
constexpr i32 kNoFragmentInterlock = 1;
constexpr i32 kNoZcull = 2;

enum class DeviceInfo : u32 {
    Major = 0,
    Minor = 1,
    TextureDescriptorSize = 0x0f,
    SamplerDescriptorSize = 0x10,
    ReservedTextureDescriptors = 0x11,
    ReservedSamplerDescriptors = 0x12,
    CommandAlignment = 0x13,
    ControlAlignment = 0x14,
    MinCommandSize = 0x15,
    MinControlSize = 0x16,
    MaxTexturePoolSize = 0x24,
    MaxSamplerPoolSize = 0x25,
    ZCullSaveRestoreAlignment = 0x36,
    MemoryPoolPageSize = 0x3a,
    ShaderCodePadding = 0x4e,
};

std::optional<u32> DeviceInteger(DeviceInfo item, u32 minor) {
    switch (item) {
    case DeviceInfo::Major:
        return 55;
    case DeviceInfo::Minor:
        return minor;
    case DeviceInfo::TextureDescriptorSize:
    case DeviceInfo::SamplerDescriptorSize:
    case DeviceInfo::ZCullSaveRestoreAlignment:
        return 32;
    case DeviceInfo::MaxTexturePoolSize:
        return kMaxTextureDescriptors;
    case DeviceInfo::MaxSamplerPoolSize:
        return kMaxSamplerDescriptors;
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
    case DeviceInfo::MemoryPoolPageSize:
        return Pool::kPage;
    case DeviceInfo::ShaderCodePadding:
        return 1024;
    }
    return {};
}

struct QueueBuilder {
    struct Size {
        u32 bytes{}, set{};
        u64 Or(u32 fallback) const { return set ? bytes : fallback; }
    };

    u64 device;
    u64 memory{};
    u32 memory_size{};
    QueueId primary{};
    i32 flags{}, priority{100};
    Size command{}, compute{}, control{}, flush{};

    template <Function fn>
    Size& Field() {
        using enum Function;
        if constexpr (fn == QueueBuilderGetCommandMemorySize || fn == QueueBuilderSetCommandMemorySize) {
            return command;
        } else if constexpr (fn == QueueBuilderGetComputeMemorySize ||
                             fn == QueueBuilderSetComputeMemorySize) {
            return compute;
        } else if constexpr (fn == QueueBuilderGetControlMemorySize ||
                             fn == QueueBuilderSetControlMemorySize) {
            return control;
        } else {
            static_assert(fn == QueueBuilderGetCommandFlushThreshold ||
                          fn == QueueBuilderSetCommandFlushThreshold);
            return flush;
        }
    }

    u64 RequiredMemory() const {
        constexpr auto page = [](u64 size) { return (size + 0xfff) & ~u64{0xfff}; };
        constexpr u64 kInterlock = 1024 + 2 * 128 * 4;
        u64 area = 0x7b00 + ((flags & kNoFragmentInterlock) ? 0 : kInterlock);
        if (!(flags & kNoZcull)) {
            area = page(area) + 0x1000;
        }
        area += compute.Or(0x40000) / 0x800 * 0x800;
        return command.Or(0x10000) + control.Or(0x4000) + page(area);
    }
};
static_assert(sizeof(QueueBuilder) == 0x40);

struct BufferBuilder {
    u64 device, pool{};
    i64 offset{};
    u64 size{};
    PoolId id{};
};
static_assert(sizeof(BufferBuilder) <= 0x28);

struct EventBuilder {
    u64 pool;
    i64 offset;
    PoolId id;
};
static_assert(sizeof(EventBuilder) <= 0x20);

template <class Binding>
Outcome MappedAccess(Memory memory, GuestRange storage, i32 flags, const Binding& args, Frame<u64>& frame) {
    using enum Function;
    constexpr auto fn = Binding::kFunction;
    if constexpr (fn == MemoryPoolMap || fn == BufferMap) {
        if (flags & Pool::kCpuNoAccess) {
            ReturnA64<Binding>(frame.core[0], 0);
        } else if (memory.View(storage).empty()) {
            return std::unexpected(Error::InvalidMemory);
        } else {
            ReturnA64<Binding>(frame.core[0], storage.address);
        }
    } else {
        if ((flags & Pool::kCpuNoAccess) || args.offset < 0 || !args.size || args.size > storage.size ||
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
        std::array<u32, 2 * (kNames.size() + 1)> words{};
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
                GuestRefill{},
                [this](u64 address, u64 view) {
                    auto image = textures_.Surface(address, view);
                    if (image && !resources_.Address(image->value.storage.pool)) {
                        return decltype(image){std::unexpected(Error::InvalidObject)};
                    }
                    return image;
                },
                [this](u64 address) { return FindSync(address); },
                [this](u64 address) { return FindEvent(address); },
                [this](DescriptorKind kind, u64 address) {
                    const auto* pool = FindDescriptors(kind, address);
                    return pool ? std::optional{pool->Range()} : std::nullopt;
                },
                [this](u64 address, i32 stages) { return BindGraphics(address, stages); },
                [this](u64 address, u32 index) -> std::expected<void, Error> {
                    const auto* program = FindProgram(address);
                    if (!program) {
                        return std::unexpected(Error::InvalidObject);
                    }
                    if (index >= program->stages.size() || !program->stages[index] ||
                        program->stages[index]->subroutines) {
                        return std::unexpected(Error::Unsupported);
                    }
                    return {};
                }},
      resources_{mappings, memory}, replay_{renderer, resources_}, renderer_{renderer}, display_(display) {}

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
    if (offset % kStride || offset >= kStride * kNames.size()) {
        return {};
    }
    return static_cast<Function>(offset / kStride);
}

u64 Guest::CallbackReturn() const {
    return code_base_ + kStride * kNames.size();
}

Outcome Guest::ResumeRecording(Function fn, Frame<u64>& frame) {
    const auto result = recorder_.ResumeRecording(frame.core[0]);
    if (!result) {
        return std::unexpected(result.error());
    }
    if (fn == Function::CommandBufferEndRecording && *result) {
        frame.core[0] = *result;
    }
    return {};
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

const PoolEvent* Guest::FindEvent(u64 address) const {
    const auto it = events_.find(address);
    if (it == events_.end() || memory_.Read<u64>(address) != it->second.serial) {
        return nullptr;
    }
    const auto* pool = recorder_.FindPool(it->second.pool);
    return pool && pool->id == it->second.id ? &it->second : nullptr;
}

Result Guest::Submit(Queue& queue, std::span<const Handle> handles, Inputs inputs) {
    inputs.register_graphics = [this](const GraphicsShaders& shaders) { return RegisterGraphics(shaders); };
    inputs.specialize_pre_raster = [this](ShaderHash hash, shader::ViewportSwizzle axes, bool last) {
        return SpecializePreRaster(hash, axes, last);
    };
    inputs.graphics_layout = [this](ShaderHash hash) {
        return std::span<const Descriptor>{modules_.at(hash).layout};
    };
    inputs.near_zero = device_.near_zero;
    inputs.upper_left = device_.upper_left;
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
        const auto count = replay_.Pump();
        if (replay_.Failed()) {
            return std::unexpected(Error::InvalidMemory);
        }
        return count;
    } catch (const MappedResources::MissingGeneration&) {
        return std::unexpected(Error::InvalidMemory);
    }
}

bool Guest::Complete(Submission submission) {
    if (present_failed_ || resources_.Failed() || !replay_.Complete(submission)) {
        return false;
    }
    if (window_ && window_->pending && window_->pending->submission.queue == submission.queue &&
        window_->pending->submission.id == submission.id) {
        present_failed_ = !Present();
    }
    return !present_failed_;
}

bool Guest::Resume(Wait wait, Frame<u64>& frame, bool expired) const {
    if (present_failed_ || resources_.Failed() || replay_.Failed()) {
        return false;
    }
    const bool done = replay_.Finished(wait.target);
    if (!done && !(expired && wait.timeout_ns && *wait.timeout_ns <= std::numeric_limits<i64>::max())) {
        return false;
    }
    if (wait.timeout_ns) {
        frame.core[0] = done ? 1 : Wait::kTimeoutExpired;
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
        if (device_.address || !device_generation_) {
            return std::unexpected(Error::InvalidState);
        }
        if (!memory_.Write(args.d.address, kDevice)) {
            return std::unexpected(Error::InvalidMemory);
        }
        device_ = DeviceState{args.d.address};
        return give(1);
    } else if constexpr (fn == DeviceGetTextureHandle || fn == DeviceGetSeparateTextureHandle ||
                         fn == DeviceGetSeparateSamplerHandle || fn == DeviceGetTexelFetchHandle ||
                         fn == DeviceGetImageHandle) {
        if (!Device(args.d.address)) {
            return std::unexpected(Error::InvalidObject);
        }
        u32 texture{}, sampler{};
        if constexpr (fn == DeviceGetTextureHandle) {
            texture = static_cast<u32>(args.texture);
            sampler = static_cast<u32>(args.sampler);
        } else if constexpr (fn == DeviceGetSeparateSamplerHandle) {
            sampler = static_cast<u32>(args.id);
        } else {
            texture = static_cast<u32>(args.id);
        }
        if (texture >= kMaxTextureDescriptors || sampler >= kMaxSamplerDescriptors) {
            return std::unexpected(Error::InvalidHandle);
        }
        constexpr bool alone = fn == DeviceGetSeparateTextureHandle || fn == DeviceGetTexelFetchHandle;
        return give(texture | (u64{sampler} << 20) | (u64{alone} << 32));
    } else if constexpr (fn == DeviceGetCurrentTimestampInNanoseconds ||
                         fn == DeviceGetTimestampInNanoseconds) {
        if (!Device(args.d.address)) {
            return std::unexpected(Error::InvalidObject);
        }
        if constexpr (fn == DeviceGetTimestampInNanoseconds) {
            const auto data = memory_.Read<CounterData>(args.counter.address);
            if (!data) {
                return std::unexpected(Error::InvalidMemory);
            }
            return give(Nanoseconds(data->ticks));
        } else {
            const auto ns = renderer_.TimestampNanoseconds();
            if (!ns) {
                return Unsupported(fn);
            }
            return give(Nanoseconds(GraphicsTicks(*ns)));
        }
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
    } else if constexpr (fn == SetExternalDebuggerEnabledNVX) {
        return {};
    } else if constexpr (fn == DeviceApplyDeferredFinalizes || fn == DeviceSetIntermediateShaderCache ||
                         fn == DeviceInstallDebugCallback || fn == DeviceWalkDebugDatabase ||
                         fn == DeviceIsExternalDebuggerAttached || fn == DeviceGenerateDebugDomainId) {
        if (!Device(args.d.address)) {
            return std::unexpected(Error::InvalidObject);
        }
        if constexpr (fn == DeviceIsExternalDebuggerAttached) {
            return give(0);
        } else if constexpr (fn == DeviceGenerateDebugDomainId) {
            return give(next_debug_domain_++);
        }
    } else if constexpr (fn == DeviceSetAutomaticCheckpointsByDebugGroup ||
                         fn == DeviceSetAutomaticCheckpointsEnable ||
                         fn == DeviceSetAutomaticCheckpointsMask ||
                         fn == DeviceSetAutomaticCheckpointsSamplingInterval ||
                         fn == DeviceSetCheckpointCallStacksEnable ||
                         fn == DeviceSetCheckpointMaxCallStacksDepth) {
        if (!Device(args.d.address)) {
            return std::unexpected(Error::InvalidObject);
        }
        return give(1);
    } else if constexpr (fn == DeviceSetDebugLabel) {
        if (!Device(args.o.address)) {
            return std::unexpected(Error::InvalidObject);
        }
    } else if constexpr (fn == QueueSetDebugLabel) {
        if (!FindQueue(args.o.address)) {
            return std::unexpected(Error::InvalidObject);
        }
    } else if constexpr (fn == ProgramSetDebugLabel) {
        if (!FindProgram(args.o.address)) {
            return std::unexpected(Error::InvalidObject);
        }
    } else if constexpr (fn == SyncSetDebugLabel) {
        if (!FindSync(args.o.address)) {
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
            !textures_.Empty() || !buffers_.empty() || !events_.empty() || recorder_.HasBuffers() ||
            !samplers_.empty() || !descriptor_pools_.empty() || !programs_.empty() || window_) {
            return std::unexpected(Error::InvalidState);
        }
        if (!memory_.Write(device_.address, u64{})) {
            return std::unexpected(Error::InvalidMemory);
        }
        recorder_.RetireLists();
        device_ = {};
        ++device_generation_;
    } else if constexpr (fn == ProgramInitialize) {
        if (!Device(args.d.address) || programs_.contains(args.p.address)) {
            return std::unexpected(Error::InvalidObject);
        }
        const ProgramRecord record{.serial = next_program_};
        if (!memory_.Write(args.p.address, record)) {
            return std::unexpected(Error::InvalidMemory);
        }
        programs_.emplace(args.p.address, GuestProgram{record});
        ++next_program_;
        return give(1);
    } else if constexpr (fn == ProgramFinalize || fn == ProgramSetSubroutineLinkage ||
                         fn == ProgramSetSampleShading || fn == ProgramGetSubtileSize ||
                         fn == ProgramSetShaders || fn == ProgramSetShadersExt) {
        const auto address = args.p.address;
        if (!FindProgram(address)) {
            return std::unexpected(Error::InvalidObject);
        }
        if constexpr (fn == ProgramFinalize) {
            if (!memory_.Write(address, u32{})) {
                return std::unexpected(Error::InvalidMemory);
            }
            programs_.erase(address);
        } else if constexpr (fn == ProgramSetSampleShading) {
            if (args.mode != 0) {
                return Unsupported(fn);
            }
        } else if constexpr (fn == ProgramGetSubtileSize) {
            return give(0);
        } else if constexpr (fn == ProgramSetShaders || fn == ProgramSetShadersExt) {
            const auto set =
                programs_.at(address).SetShaders(memory_, resources_, address, next_program_, args.n,
                                                 args.sd.address, fn == ProgramSetShadersExt);
            if (!set) {
                if (set.error() == Error::Unsupported) {
                    return Unsupported(fn);
                }
                return std::unexpected(set.error());
            }
            if (*set) {
                ++next_program_;
            }
            return give(*set);
        } else {
            return give(programs_.at(address).Link(memory_, args.n, args.maps.address));
        }
    } else if constexpr (fn == QueueBuilderSetDevice) {
        if (!Device(args.d.address)) {
            return std::unexpected(Error::InvalidObject);
        }
        if (!memory_.Write(args.b.address, args.d.address)) {
            return std::unexpected(Error::InvalidMemory);
        }
    } else if constexpr (fn == QueueBuilderSetDefaults) {
        const auto device = memory_.Read<u64>(args.b.address);
        if (!device || !memory_.Write(args.b.address, QueueBuilder{*device})) {
            return std::unexpected(Error::InvalidMemory);
        }
    } else if constexpr (fn == QueueInitialize ||
                         kNames[static_cast<u16>(fn)].starts_with("nvnQueueBuilder")) {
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
        } else if constexpr (fn == QueueBuilderGetMemory) {
            return give(builder->memory);
        } else if constexpr (fn == QueueBuilderGetMemorySize) {
            return give(builder->memory_size);
        } else if constexpr (fn == QueueBuilderGetQueueMemorySize) {
            if (!Device(builder->device)) {
                return std::unexpected(Error::InvalidObject);
            }
            if (builder->flags & ~(kNoFragmentInterlock | kNoZcull)) {
                return Unsupported(fn);
            }
            return give(builder->RequiredMemory());
        } else if constexpr (fn == QueueBuilderSetFlags) {
            builder->flags = args.flags;
        } else if constexpr (fn == QueueBuilderSetQueuePriority) {
            builder->priority = args.priority;
        } else if constexpr (fn == QueueBuilderSetQueueMemory) {
            builder->memory = args.memory.address;
            builder->memory_size = static_cast<u32>(args.size);
        } else if constexpr (fn == QueueBuilderSetPrimaryQueue) {
            const auto* primary = FindQueue(args.primary.address);
            if (args.primary.address && !primary) {
                return std::unexpected(Error::InvalidObject);
            }
            builder->primary = primary ? primary->id : QueueId{};
        } else if constexpr (fn == QueueInitialize) {
            if (!Device(builder->device) || queues_.contains(args.q.address)) {
                return std::unexpected(Error::InvalidObject);
            }
            if (builder->flags || builder->priority != 100 || builder->memory || builder->memory_size ||
                builder->primary != QueueId{} || builder->command.set || builder->compute.set ||
                builder->control.set || builder->flush.set) {
                return Unsupported(fn);
            }
            if (!next_queue_) {
                return std::unexpected(Error::LimitExceeded);
            }
            const QueueId id{next_queue_};
            if (!memory_.Write(args.q.address, id)) {
                return std::unexpected(Error::InvalidMemory);
            }
            if (!replay_.Open(id, SyncpointId{next_queue_++}, device_.upper_left)) {
                return std::unexpected(Error::InvalidState);
            }
            queues_.emplace(args.q.address, Queue{id});
            return give(1);
        } else {
            auto& size = builder->template Field<fn>();
            if constexpr (requires { args.size.address; }) {
                if (!memory_.Write(args.size.address, size.set ? size.bytes : 0u)) {
                    return std::unexpected(Error::InvalidMemory);
                }
                return give(size.set);
            } else {
                size = {static_cast<u32>(args.size), 1};
            }
        }
        if (!memory_.Write(args.b.address, *builder)) {
            return std::unexpected(Error::InvalidMemory);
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
    } else if constexpr (fn == MemoryPoolMapVirtual) {
        const auto* pool = recorder_.FindPool(args.p.address);
        if (!pool || !pool->Virtual()) {
            return std::unexpected(Error::InvalidObject);
        }
        if (args.n < 0 || static_cast<u32>(args.n) > kHandleLimit) {
            return std::unexpected(Error::LimitExceeded);
        }
        struct MappingRequest {
            u64 physical;
            i64 source, offset;
            u64 size;
            i32 storage_class, padding;
        };
        static_assert(sizeof(MappingRequest) == 40);
        const auto bytes =
            memory_.ReadBytes({args.requests.address, static_cast<u64>(args.n) * sizeof(MappingRequest)});
        if (args.n && bytes.empty()) {
            return std::unexpected(Error::InvalidMemory);
        }
        for (std::size_t at = 0; at < bytes.size(); at += sizeof(MappingRequest)) {
            MappingRequest request;
            std::memcpy(&request, bytes.data() + at, sizeof(request));
            const auto* physical = request.physical ? recorder_.FindPool(request.physical) : nullptr;
            if (physical && request.storage_class) {
                return Unsupported(fn);
            }
            if (request.offset < 0 || (request.physical && (!physical || request.source < 0)) ||
                !resources_.MapVirtual(pool->id, static_cast<u64>(request.offset), request.size, physical,
                                       static_cast<u64>(request.source))) {
                return give(0);
            }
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
                         fn == BufferFlushMappedRange || fn == BufferInvalidateMappedRange ||
                         fn == BufferGetDebugID || fn == BufferSetDebugLabel) {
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
            if constexpr (fn == BufferGetDebugID || fn == BufferSetDebugLabel) {
                return give(0);
            } else if constexpr (fn == BufferGetMemoryPool) {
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
    } else if constexpr (fn == EventBuilderSetDefaults || fn == EventBuilderSetStorage) {
        EventBuilder builder{};
        if constexpr (fn == EventBuilderSetStorage) {
            const auto* pool = recorder_.FindPool(args.pool.address);
            if (!pool) {
                return std::unexpected(Error::InvalidObject);
            }
            builder = {args.pool.address, args.offset, pool->id};
        }
        if (!memory_.Write(args.b.address, builder)) {
            return std::unexpected(Error::InvalidMemory);
        }
    } else if constexpr (fn == EventBuilderGetStorage || fn == EventBuilderGetMemoryPool ||
                         fn == EventBuilderGetMemoryOffset || fn == EventInitialize) {
        const auto builder = memory_.Read<EventBuilder>(args.b.address);
        if (!builder) {
            return std::unexpected(Error::InvalidMemory);
        }
        if constexpr (fn == EventBuilderGetMemoryOffset) {
            return give(static_cast<u64>(builder->offset));
        } else if constexpr (fn == EventInitialize) {
            if (events_.contains(args.e.address)) {
                return std::unexpected(Error::InvalidObject);
            }
            const auto* pool = recorder_.FindPool(builder->pool);
            if (!pool || pool->id != builder->id || !Device(pool->description.device)) {
                return give(0);
            }
            constexpr i32 kNoAccess = 1 | 8;
            const auto slice = pool->Slice(builder->offset, sizeof(u32));
            const auto base = resources_.Address(pool->id);
            if (!slice || !base || slice->address % 4 || builder->offset % 4 ||
                (pool->description.flags & kNoAccess)) {
                return give(0);
            }
            const auto offset = static_cast<u64>(builder->offset);
            auto storage = resources_.Buffer(*base + offset, sizeof(u32));
            if (!storage || storage->value.pool != pool->id || storage->value.offset != offset ||
                storage->value.size != sizeof(u32) || memory_.View(*slice).empty()) {
                return std::unexpected(Error::InvalidMemory);
            }
            if (!next_event_) {
                return std::unexpected(Error::LimitExceeded);
            }
            if (!memory_.Write(args.e.address, next_event_)) {
                return std::unexpected(Error::InvalidMemory);
            }
            EventWord word{memory_, {slice->address, std::move(storage->owner)}};
            events_.emplace(args.e.address, PoolEvent{next_event_++, builder->pool, pool->id, builder->offset,
                                                      std::move(word)});
            return give(1);
        } else {
            if constexpr (fn == EventBuilderGetStorage) {
                if (!memory_.Write(args.offset.address, builder->offset)) {
                    return std::unexpected(Error::InvalidMemory);
                }
            }
            return give(builder->pool);
        }
    } else if constexpr (fn == EventFinalize) {
        const auto it = events_.find(args.e.address);
        if (it == events_.end() || memory_.Read<u64>(args.e.address) != it->second.serial) {
            return std::unexpected(Error::InvalidObject);
        }
        if (!memory_.Write(args.e.address, u64{})) {
            return std::unexpected(Error::InvalidMemory);
        }
        events_.erase(it);
    } else if constexpr (fn == EventGetValue || fn == EventSignal || fn == EventGetMemoryPool ||
                         fn == EventGetMemoryOffset) {
        const auto* event = FindEvent(args.e.address);
        if (!event) {
            return std::unexpected(Error::InvalidObject);
        }
        if constexpr (fn == EventGetMemoryPool) {
            return give(event->pool);
        } else if constexpr (fn == EventGetMemoryOffset) {
            return give(static_cast<u64>(event->offset));
        } else if constexpr (fn == EventSignal) {
            const auto mode = static_cast<u32>(args.mode);
            if (mode > 1) {
                return Unsupported(fn);
            }
            if (!event->word.Signal(mode == 1, args.value)) {
                return std::unexpected(Error::InvalidMemory);
            }
        } else {
            const auto value = event->word.Read();
            if (!value) {
                return std::unexpected(Error::InvalidMemory);
            }
            return give(*value);
        }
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
            return give(Wait::kTimeoutExpired);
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
        } else if constexpr (fn == QueueGetError) {
            return give(kGpuNoError);
        } else if constexpr (fn == QueueGetTotalCommandMemoryUsed || fn == QueueGetTotalControlMemoryUsed ||
                             fn == QueueGetTotalComputeMemoryUsed || fn == QueueResetMemoryUsageCounts) {
            return give(0);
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
    if (resources_.Failed() || replay_.Failed()) {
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
    case DeviceGetTextureHandle:
        return route(a64::DeviceGetTextureHandle{});
    case DeviceGetSeparateTextureHandle:
        return route(a64::DeviceGetSeparateTextureHandle{});
    case DeviceGetSeparateSamplerHandle:
        return route(a64::DeviceGetSeparateSamplerHandle{});
    case DeviceGetTexelFetchHandle:
        return route(a64::DeviceGetTexelFetchHandle{});
    case DeviceGetImageHandle:
        return route(a64::DeviceGetImageHandle{});
    case DeviceGetCurrentTimestampInNanoseconds:
        return route(a64::DeviceGetCurrentTimestampInNanoseconds{});
    case DeviceGetTimestampInNanoseconds:
        return route(a64::DeviceGetTimestampInNanoseconds{});
    case DeviceGetInteger:
        return route(a64::DeviceGetInteger{});
    case SetExternalDebuggerEnabledNVX:
        return route(a64::SetExternalDebuggerEnabledNVX{});
    case DeviceIsExternalDebuggerAttached:
        return route(a64::DeviceIsExternalDebuggerAttached{});
    case DeviceInstallDebugCallback:
        return route(a64::DeviceInstallDebugCallback{});
    case DeviceWalkDebugDatabase:
        return route(a64::DeviceWalkDebugDatabase{});
    case DeviceGenerateDebugDomainId:
        return route(a64::DeviceGenerateDebugDomainId{});
    case DeviceSetAutomaticCheckpointsByDebugGroup:
        return route(a64::DeviceSetAutomaticCheckpointsByDebugGroup{});
    case DeviceSetAutomaticCheckpointsEnable:
        return route(a64::DeviceSetAutomaticCheckpointsEnable{});
    case DeviceSetAutomaticCheckpointsMask:
        return route(a64::DeviceSetAutomaticCheckpointsMask{});
    case DeviceSetAutomaticCheckpointsSamplingInterval:
        return route(a64::DeviceSetAutomaticCheckpointsSamplingInterval{});
    case DeviceSetCheckpointCallStacksEnable:
        return route(a64::DeviceSetCheckpointCallStacksEnable{});
    case DeviceSetCheckpointMaxCallStacksDepth:
        return route(a64::DeviceSetCheckpointMaxCallStacksDepth{});
    case DeviceSetDebugLabel:
        return route(a64::DeviceSetDebugLabel{});
    case QueueSetDebugLabel:
        return route(a64::QueueSetDebugLabel{});
    case ProgramSetDebugLabel:
        return route(a64::ProgramSetDebugLabel{});
    case SyncSetDebugLabel:
        return route(a64::SyncSetDebugLabel{});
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
    case ProgramInitialize:
        return route(a64::ProgramInitialize{});
    case ProgramFinalize:
        return route(a64::ProgramFinalize{});
    case ProgramSetSampleShading:
        return route(a64::ProgramSetSampleShading{});
    case ProgramGetSubtileSize:
        return route(a64::ProgramGetSubtileSize{});
    case ProgramSetShaders:
        return route(a64::ProgramSetShaders{});
    case ProgramSetShadersExt:
        return route(a64::ProgramSetShadersExt{});
    case ProgramSetSubroutineLinkage:
        return route(a64::ProgramSetSubroutineLinkage{});
    case MemoryPoolInitialize:
        return route(a64::MemoryPoolInitialize{});
    case MemoryPoolFinalize:
        return route(a64::MemoryPoolFinalize{});
    case MemoryPoolGetBufferAddress:
        return route(a64::MemoryPoolGetBufferAddress{});
    case MemoryPoolMap:
        return route(a64::MemoryPoolMap{});
    case MemoryPoolMapVirtual:
        return route(a64::MemoryPoolMapVirtual{});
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
    case BufferGetDebugID:
        return route(a64::BufferGetDebugID{});
    case BufferSetDebugLabel:
        return route(a64::BufferSetDebugLabel{});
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
    case QueueBuilderSetQueuePriority:
        return route(a64::QueueBuilderSetQueuePriority{});
    case QueueBuilderGetCommandMemorySize:
        return route(a64::QueueBuilderGetCommandMemorySize{});
    case QueueBuilderSetCommandMemorySize:
        return route(a64::QueueBuilderSetCommandMemorySize{});
    case QueueBuilderGetControlMemorySize:
        return route(a64::QueueBuilderGetControlMemorySize{});
    case QueueBuilderSetControlMemorySize:
        return route(a64::QueueBuilderSetControlMemorySize{});
    case QueueBuilderGetComputeMemorySize:
        return route(a64::QueueBuilderGetComputeMemorySize{});
    case QueueBuilderSetComputeMemorySize:
        return route(a64::QueueBuilderSetComputeMemorySize{});
    case QueueBuilderGetCommandFlushThreshold:
        return route(a64::QueueBuilderGetCommandFlushThreshold{});
    case QueueBuilderSetCommandFlushThreshold:
        return route(a64::QueueBuilderSetCommandFlushThreshold{});
    case QueueBuilderSetQueueMemory:
        return route(a64::QueueBuilderSetQueueMemory{});
    case QueueBuilderSetPrimaryQueue:
        return route(a64::QueueBuilderSetPrimaryQueue{});
    case QueueBuilderGetMemory:
        return route(a64::QueueBuilderGetMemory{});
    case QueueBuilderGetMemorySize:
        return route(a64::QueueBuilderGetMemorySize{});
    case QueueBuilderGetQueueMemorySize:
        return route(a64::QueueBuilderGetQueueMemorySize{});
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
    case QueueGetError:
        return route(a64::QueueGetError{});
    case QueueGetTotalCommandMemoryUsed:
        return route(a64::QueueGetTotalCommandMemoryUsed{});
    case QueueGetTotalControlMemoryUsed:
        return route(a64::QueueGetTotalControlMemoryUsed{});
    case QueueGetTotalComputeMemoryUsed:
        return route(a64::QueueGetTotalComputeMemoryUsed{});
    case QueueResetMemoryUsageCounts:
        return route(a64::QueueResetMemoryUsageCounts{});
    case QueueFenceSync:
        return route(a64::QueueFenceSync{});
    case QueueWaitSync:
        return route(a64::QueueWaitSync{});
    case EventBuilderSetDefaults:
        return route(a64::EventBuilderSetDefaults{});
    case EventBuilderSetStorage:
        return route(a64::EventBuilderSetStorage{});
    case EventBuilderGetStorage:
        return route(a64::EventBuilderGetStorage{});
    case EventBuilderGetMemoryPool:
        return route(a64::EventBuilderGetMemoryPool{});
    case EventBuilderGetMemoryOffset:
        return route(a64::EventBuilderGetMemoryOffset{});
    case EventInitialize:
        return route(a64::EventInitialize{});
    case EventFinalize:
        return route(a64::EventFinalize{});
    case EventGetMemoryPool:
        return route(a64::EventGetMemoryPool{});
    case EventGetMemoryOffset:
        return route(a64::EventGetMemoryOffset{});
    case EventGetValue:
        return route(a64::EventGetValue{});
    case EventSignal:
        return route(a64::EventSignal{});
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
    const bool descriptor = Name(fn).starts_with("nvnSamplerPool") || Name(fn).starts_with("nvnTexturePool");
    if (descriptor || Name(fn).starts_with("nvnSampler")) {
        auto result = descriptor ? InvokeDescriptor(fn, frame) : InvokeSampler(fn, frame);
        if (!result && result.error() == Error::Unsupported) {
            return Unsupported(fn);
        }
        return result;
    }
    if (Name(fn).starts_with("nvnWindow") || fn == QueueAcquireTexture || fn == QueuePresentTexture) {
        auto result = InvokeWindow(fn, frame);
        if (!result && result.error() == Error::Unsupported) {
            return Unsupported(fn);
        }
        return result;
    }
    if (const auto call = FindStateCall(fn)) {
        if (const auto result = call(memory_, frame); !result) {
            return std::unexpected(result.error());
        }
        return {};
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
