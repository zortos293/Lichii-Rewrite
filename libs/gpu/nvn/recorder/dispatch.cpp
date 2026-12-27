// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// Ported from nxnative (MIT), Copyright (c) 2026 seedds: dm/gfx/nvn/hle_nvn.c
// NVN enum values: Copyright (c) 2020 h1k421 (MIT)
#include "gpu/nvn/recorder/recorder.hpp"

#include <bit>
#include <cmath>
#include <limits>
#include <utility>

#include "base/unimplemented.hpp"
#include "gpu/nvn/api/bindings.hpp"
#include "gpu/nvn/recorder/return.hpp"

namespace lichii::gpu::nvn {
namespace {

struct BufferObject {
    u64 id, device;
    u64 guest_flag;
};
static_assert(offsetof(BufferObject, guest_flag) == 0x10);
static_assert(sizeof(BufferObject) <= 0x90);

struct CopyRegion {
    i32 x, y, z, width, height, depth;
};
static_assert(sizeof(CopyRegion) == 24);

constexpr i32 kMirrorX = 4, kMirrorY = 8;

std::unexpected<Error> Unsupported(Function fn) {
    Unimplemented(kNames[static_cast<u16>(fn)]);
    return std::unexpected(Error::Unsupported);
}

template <class Word, class Channel>
auto ReadColor(const Memory& memory, GuestPointer<Word, const Channel> rgba) {
    return memory.Read<std::array<Channel, 4>>(rgba.address);
}

std::expected<Pinned<ImageView>, Error> Surface(Function fn, const ImageResolver& resolve, u64 texture,
                                                u64 view, Format format, u32 samples = 1) {
    if (!resolve) {
        return Unsupported(fn);
    }
    auto image = resolve(texture, view);
    if (!image) {
        return image.error() == Error::Unsupported ? Unsupported(fn) : std::unexpected(image.error());
    }
    if (!image->owner) {
        return std::unexpected(Error::InvalidObject);
    }
    const auto& value = image->value;
    const bool buffer_copy =
        fn == Function::CommandBufferCopyBufferToTexture || fn == Function::CommandBufferCopyTextureToBuffer;
    const bool integer_color =
        format == Format::Rgba8Unorm &&
        (fn == Function::CommandBufferSetRenderTargets || fn == Function::CommandBufferCopyTextureToBuffer) &&
        (value.format == Format::Rgba8Uint || value.format == Format::Rgba8Sint);
    const bool packed_depth = format == Format::D32Float && value.format == Format::D24UnormS8Uint;
    const bool multisample_color =
        value.samples == 4 && value.format == Format::Rgba8Unorm &&
        (fn == Function::CommandBufferSetRenderTargets || fn == Function::CommandBufferClearTexture);
    if ((!integer_color && !packed_depth && value.format != format) ||
        (value.samples != samples && !multisample_color) ||
        (value.samples == 4 && !std::holds_alternative<BlockLinear>(value.layout)) || value.levels != 1 ||
        value.base_layer || value.base_mip ||
        (!buffer_copy && (value.extent.depth != 1 || value.layers != 1))) {
        return Unsupported(fn);
    }
    return image;
}

std::expected<CopyImages, Error> Downsample(Function fn, const Memory& memory, const ImageResolver& resolve,
                                            u64 source, u64 source_view, u64 destination,
                                            u64 destination_view) {
    const auto endpoint = [&](u64 texture, u64 view,
                              u32 samples) -> std::expected<Pinned<ImageRegion>, Error> {
        auto image = Surface(fn, resolve, texture, view, Format::Rgba8Unorm, samples);
        if (!image) {
            return std::unexpected(image.error());
        }
        if (view && memory.Read<u8>(view) != 0) {
            return Unsupported(fn);
        }
        const auto extent = image->value.extent;
        return Pinned<ImageRegion>{{image->value, {0, 0, extent.width, extent.height}},
                                   std::move(image->owner)};
    };
    auto from = endpoint(source, source_view, 4);
    if (!from) {
        return std::unexpected(from.error());
    }
    auto to = endpoint(destination, destination_view, 1);
    if (!to) {
        return std::unexpected(to.error());
    }
    const auto& a = from->value.image;
    const auto& b = to->value.image;
    if (a.extent != b.extent ||
        (a.storage.pool == b.storage.pool && a.storage.offset < b.storage.offset + b.storage.size &&
         b.storage.offset < a.storage.offset + a.storage.size)) {
        return Unsupported(fn);
    }
    return CopyImages{std::move(*from), std::move(*to), false, false};
}

std::expected<Pinned<ImageRegion>, Error>
Region(Function fn, const Memory& memory, const ImageResolver& resolve, u64 texture, u64 view, u64 address) {
    const auto format = fn == Function::CommandBufferClearTexturei    ? Format::Rgba8Sint
                        : fn == Function::CommandBufferClearTextureui ? Format::Rgba8Uint
                                                                      : Format::Rgba8Unorm;
    auto image = Surface(fn, resolve, texture, view, format);
    if (!image) {
        return std::unexpected(image.error());
    }
    const auto region = memory.Read<CopyRegion>(address);
    if (!region) {
        return std::unexpected(Error::InvalidMemory);
    }
    const auto [x, y, z, width, height, depth] = *region;
    auto& value = image->value;
    const auto extent = value.extent;
    if (z < 0 || depth != 1 || x < 0 || y < 0 || width <= 0 || height <= 0 || i64{x} + width > extent.width ||
        i64{y} + height > extent.height ||
        static_cast<u32>(z) >= (value.layers > 1 ? value.layers : extent.depth)) {
        return Unsupported(fn);
    }
    auto slice = static_cast<u32>(z);
    if (value.layers > 1) {
        if (extent.depth != 1 || !value.layer_stride || !value.storage.size ||
            value.layer_stride > (value.storage.size - 1) / (value.layers - 1)) {
            return Unsupported(fn);
        }
        value.storage.offset += slice * value.layer_stride;
        value.storage.size -= (value.layers - 1) * value.layer_stride;
        value.layers = 1;
        value.layer_stride = 0;
        slice = 0;
    }
    const Rect rect{x, y, static_cast<u32>(width), static_cast<u32>(height)};
    return Pinned<ImageRegion>{{value, rect, slice}, std::move(image->owner)};
}

} // namespace

template <class Binding>
Result Recorder::Execute(const Binding& args) {
    using enum Function;
    constexpr auto fn = Binding::kFunction;
    if constexpr (fn == MemoryPoolBuilderSetDefaults) {
        if (!memory_.Write(args.b.address, PoolBuilder{})) {
            return std::unexpected(Error::InvalidMemory);
        }
    } else if constexpr (fn == MemoryPoolBuilderSetStorage || fn == MemoryPoolBuilderSetDevice ||
                         fn == MemoryPoolBuilderSetFlags || fn == MemoryPoolBuilderSetNativeHandleNVX ||
                         fn == MemoryPoolBuilderGetDevice || fn == MemoryPoolBuilderGetMemory ||
                         fn == MemoryPoolBuilderGetSize || fn == MemoryPoolBuilderGetFlags ||
                         fn == MemoryPoolInitialize) {
        auto builder = memory_.Read<PoolBuilder>(args.b.address);
        if (!builder) {
            return std::unexpected(Error::InvalidMemory);
        }
        if constexpr (fn == MemoryPoolInitialize) {
            if (builder->native_handle) {
                return Unsupported(fn);
            }
            return pools_.Initialize(args.p.address, *builder);
        } else if constexpr (fn == MemoryPoolBuilderGetDevice) {
            return builder->device;
        } else if constexpr (fn == MemoryPoolBuilderGetMemory) {
            return builder->storage.address;
        } else if constexpr (fn == MemoryPoolBuilderGetSize) {
            return builder->storage.size;
        } else if constexpr (fn == MemoryPoolBuilderGetFlags) {
            return static_cast<u32>(builder->flags);
        } else if constexpr (fn == MemoryPoolBuilderSetStorage) {
            builder->storage = {args.memory.address, args.size};
            builder->native_handle = 0;
        } else if constexpr (fn == MemoryPoolBuilderSetNativeHandleNVX) {
            builder->storage = {};
            builder->native_handle = static_cast<u32>(args.handle);
        } else if constexpr (fn == MemoryPoolBuilderSetDevice) {
            builder->device = args.d.address;
        } else if constexpr (fn == MemoryPoolBuilderSetFlags) {
            builder->flags = args.flags;
        }
        if (!memory_.Write(args.b.address, *builder)) {
            return std::unexpected(Error::InvalidMemory);
        }
    } else if constexpr (fn == MemoryPoolGetFlags || fn == MemoryPoolGetSize ||
                         fn == MemoryPoolSetDebugLabel) {
        const auto* pool = pools_.Find(args.p.address);
        if (!pool) {
            return std::unexpected(Error::InvalidObject);
        }
        if constexpr (fn == MemoryPoolSetDebugLabel) {
            return 0;
        } else if constexpr (fn == MemoryPoolGetSize) {
            return pool->description.storage.size;
        }
        return static_cast<u32>(pool->description.flags);
    } else if constexpr (fn == MemoryPoolFinalize) {
        const auto pool = pools_.Finalize(args.p.address);
        if (!pool) {
            return std::unexpected(Error::InvalidObject);
        }
        Retire(*pool);
    } else if constexpr (fn == DeviceFinalizeCommandHandle) {
        if (!Release(Handle{args.handle})) {
            return std::unexpected(Error::InvalidHandle);
        }
    } else if constexpr (fn == CommandBufferInitialize) {
        if (const auto it = buffers_.find(args.cb.address);
            it != buffers_.end() && it->second.open && it->second.open->refill) {
            return std::unexpected(Error::InvalidState);
        }
        const BufferObject object{next_id_++, args.d.address, 0};
        if (!memory_.Write(args.cb.address, object)) {
            return std::unexpected(Error::InvalidMemory);
        }
        buffers_.insert_or_assign(args.cb.address, Buffer{args.cb.address, object.id, object.device});
        return 1;
    } else {
        const auto command_buffer = [&] {
            if constexpr (fn == CommandBufferSetDebugLabel) {
                return args.o.address;
            } else {
                return args.cb.address;
            }
        }();
        const auto it = buffers_.find(command_buffer);
        if (it == buffers_.end() || memory_.Read<u64>(command_buffer) != it->second.id) {
            return std::unexpected(Error::InvalidObject);
        }
        auto& buffer = it->second;
        if (buffer.open && buffer.open->refill && fn != CommandBufferAddCommandMemory &&
            fn != CommandBufferAddControlMemory) {
            return std::unexpected(Error::InvalidState);
        }
        if (refilling_ && buffer.address != *refilling_) {
            return std::unexpected(Error::InvalidState);
        }
        if constexpr (fn == CommandBufferSetDebugLabel) {
            return 0;
        } else if constexpr (fn == CommandBufferFinalize) {
            if (!memory_.Write(buffer.address, BufferObject{})) {
                return std::unexpected(Error::InvalidMemory);
            }
            buffers_.erase(it);
        } else if constexpr (fn == CommandBufferAddCommandMemory) {
            return AddCommand(buffer, args.pool.address, args.offset, args.size);
        } else if constexpr (fn == CommandBufferAddControlMemory) {
            return AddControl(buffer, {args.memory.address, args.size});
        } else if constexpr (fn == CommandBufferSetMemoryCallback) {
            if (const auto* host = std::get_if<Refill>(&refill_); args.fn.address && host && !*host) {
                Unimplemented(kNames[static_cast<u16>(fn)]);
                return std::unexpected(Error::Unsupported);
            }
            buffer.callback = args.fn.address;
        } else if constexpr (fn == CommandBufferSetMemoryCallbackData) {
            buffer.data = args.data.address;
        } else if constexpr (fn == CommandBufferGetMemoryCallback) {
            return buffer.callback;
        } else if constexpr (fn == CommandBufferGetMemoryCallbackData) {
            return buffer.data;
        } else if constexpr (fn == CommandBufferSetCommandMemoryCallbackEnabled) {
            buffer.command.callback = args.on;
        } else if constexpr (fn == CommandBufferSetControlMemoryCallbackEnabled) {
            buffer.control.callback = args.on;
        } else if constexpr (fn == CommandBufferGetCommandMemorySize) {
            return buffer.command.range.size;
        } else if constexpr (fn == CommandBufferGetCommandMemoryUsed) {
            return buffer.command.used;
        } else if constexpr (fn == CommandBufferGetCommandMemoryFree) {
            return buffer.command.Free();
        } else if constexpr (fn == CommandBufferGetControlMemorySize) {
            return buffer.control.range.size;
        } else if constexpr (fn == CommandBufferGetControlMemoryUsed) {
            return buffer.control.used;
        } else if constexpr (fn == CommandBufferGetControlMemoryFree) {
            return buffer.control.Free();
        } else if constexpr (fn == CommandBufferIsRecording) {
            return buffer.open.has_value();
        } else if constexpr (fn == CommandBufferGetCopyRowStride) {
            return buffer.row_stride;
        } else if constexpr (fn == CommandBufferGetCopyImageStride) {
            return buffer.image_stride;
        } else if constexpr (fn == CommandBufferBeginRecording) {
            if (buffer.open) {
                return std::unexpected(Error::InvalidState);
            }
            buffer.open.emplace();
            Control(buffer, 0x10);
            buffer.open->started = !buffer.open->refill;
        } else if (!buffer.open) {
            return std::unexpected(Error::InvalidState);
        } else if constexpr (fn == CommandBufferEndRecording) {
            return End(buffer);
        } else if constexpr (fn == CommandBufferSetTiledCacheAction) {
            const auto action = static_cast<u32>(args.action);
            if (action < 1 || action > 6) {
                return Unsupported(fn);
            }
        } else if constexpr (fn == CommandBufferSetTiledCacheTileSize) {
            const auto valid = [](i32 axis) {
                return axis >= 16 && axis <= 16384 && std::has_single_bit(static_cast<u32>(axis));
            };
            if (!valid(args.w) || !valid(args.h)) {
                return Unsupported(fn);
            }
        } else if constexpr (fn == CommandBufferOverrideSubtileSize) {
            if (!std::in_range<u8>(args.size) || (args.on && !args.size)) {
                return Unsupported(fn);
            }
        } else if constexpr (fn == CommandBufferSetColorReductionThresholds) {
            if (args.format_class < 0 || args.format_class >= 6 || !std::in_range<u8>(args.conservative) ||
                !std::in_range<u8>(args.aggressive)) {
                return Unsupported(fn);
            }
        } else if constexpr (fn == CommandBufferSetStencilCullCriteria) {
            const auto func = static_cast<u32>(args.func);
            if (func < 1 || func > 8 || !std::in_range<u8>(args.ref) || !std::in_range<u8>(args.mask)) {
                return Unsupported(fn);
            }
        } else if constexpr (fn == CommandBufferSetColorReductionEnable ||
                             fn == CommandBufferSetZCullZF32CompressionEnable) {
            return 0;
        } else if constexpr (fn == CommandBufferInsertDebugMarker ||
                             fn == CommandBufferInsertDebugMarkerDynamic ||
                             fn == CommandBufferInsertDebugMarkerStatic ||
                             fn == CommandBufferPushDebugGroup || fn == CommandBufferPushDebugGroupDynamic ||
                             fn == CommandBufferPushDebugGroupStatic || fn == CommandBufferPopDebugGroup ||
                             fn == CommandBufferPopDebugGroupId) {
            return 0;
        } else if constexpr (fn == CommandBufferInsertCheckpointDynamic ||
                             fn == CommandBufferInsertCheckpointStatic) {
            return 1;
        } else if constexpr (fn == CommandBufferSetShaderScratchMemory) {
            const auto* pool = FindPool(args.pool.address);
            if (!pool || buffer.device != pool->description.device ||
                (pool->description.flags & Pool::kGpuNoAccess)) {
                return std::unexpected(Error::InvalidObject);
            }
            if (pool->Virtual()) {
                return Unsupported(fn);
            }
            if (!args.size || args.offset % 4096 || !pool->Slice(args.offset, args.size)) {
                return std::unexpected(Error::InvalidMemory);
            }
            return Append(buffer, SetScratch{pool->id, static_cast<u64>(args.offset), args.size});
        } else if constexpr (fn == CommandBufferBindTransformFeedbackBuffer) {
            if (args.index != 0) {
                return Unsupported(fn);
            }
            return Append(buffer, BindFeedback{{args.address, args.size}});
        } else if constexpr (fn == CommandBufferBindTransformFeedbackBuffers) {
            if (args.first != 0 || args.n != 1) {
                return Unsupported(fn);
            }
            const auto range = memory_.Read<VertexRange>(args.ranges.address);
            if (!range) {
                return std::unexpected(Error::InvalidMemory);
            }
            return Append(buffer, BindFeedback{*range});
        } else if constexpr (fn == CommandBufferBeginTransformFeedback) {
            return Append(buffer, FeedbackControl{FeedbackStep::Begin, args.control});
        } else if constexpr (fn == CommandBufferPauseTransformFeedback) {
            return Append(buffer, FeedbackControl{FeedbackStep::Pause, args.control});
        } else if constexpr (fn == CommandBufferResumeTransformFeedback) {
            return Append(buffer, FeedbackControl{FeedbackStep::Resume, args.control});
        } else if constexpr (fn == CommandBufferEndTransformFeedback) {
            return Append(buffer, FeedbackControl{FeedbackStep::End, args.control});
        } else if constexpr (fn == CommandBufferDrawTransformFeedback) {
            return Append(buffer, DrawFeedback{static_cast<i32>(args.prim), args.control});
        } else if constexpr (fn == CommandBufferBindVertexBuffer) {
            if (args.index < 0 || args.index >= 16) {
                return Unsupported(fn);
            }
            return Append(buffer,
                          BindVertexBuffers{static_cast<u32>(args.index), {{args.address, args.size}}, true});
        } else if constexpr (fn == CommandBufferSetAlphaRef) {
            return Append(buffer, SetAlphaRef{args.ref});
        } else if constexpr (fn == CommandBufferSetBlendColor) {
            const auto rgba = memory_.Read<std::array<f32, 4>>(args.rgba.address);
            if (!rgba) {
                return std::unexpected(Error::InvalidMemory);
            }
            return Append(buffer, SetBlendColor{*rgba});
        } else if constexpr (fn == CommandBufferBindBlendState || fn == CommandBufferBindColorState ||
                             fn == CommandBufferBindChannelMaskState ||
                             fn == CommandBufferBindMultisampleState || fn == CommandBufferBindPolygonState ||
                             fn == CommandBufferBindDepthStencilState ||
                             fn == CommandBufferBindVertexAttribState ||
                             fn == CommandBufferBindVertexStreamState ||
                             fn == CommandBufferBindVertexBuffers ||
                             fn == CommandBufferBindCoverageModulationTable) {
            auto state = [&] {
                if constexpr (fn == CommandBufferBindCoverageModulationTable) {
                    return ReadState(fn, args.entries.address);
                } else if constexpr (fn == CommandBufferBindVertexBuffers) {
                    return ReadState(fn, args.ranges.address, args.n, args.first);
                } else if constexpr (fn == CommandBufferBindVertexAttribState ||
                                     fn == CommandBufferBindVertexStreamState) {
                    return ReadState(fn, args.st.address, args.n);
                } else {
                    return ReadState(fn, args.st.address);
                }
            }();
            if (!state) {
                return state.error() == Error::Unsupported ? Unsupported(fn) : std::unexpected(state.error());
            }
            return Append(buffer, std::move(*state));
        } else if constexpr (fn == CommandBufferSetStencilValueMask || fn == CommandBufferSetStencilMask ||
                             fn == CommandBufferSetStencilRef) {
            const auto faces = static_cast<u32>(args.face);
            if (faces > 3) {
                return Unsupported(fn);
            }
            using enum SetStencil::Field;
            if constexpr (fn == CommandBufferSetStencilRef) {
                return Append(buffer,
                              SetStencil{Reference, static_cast<u8>(faces), static_cast<u8>(args.ref)});
            } else {
                constexpr auto field = fn == CommandBufferSetStencilMask ? WriteMask : CompareMask;
                return Append(buffer, SetStencil{field, static_cast<u8>(faces), static_cast<u8>(args.mask)});
            }
        } else if constexpr (fn == CommandBufferSetSampleMask) {
            return Append(buffer, SetSampleMask{static_cast<u32>(args.mask)});
        } else if constexpr (fn == CommandBufferSetPolygonOffsetClamp) {
            if (!std::isfinite(args.factor) || !std::isfinite(args.units * 2) || !std::isfinite(args.clamp)) {
                return Unsupported(fn);
            }
            return Append(buffer, SetPolygonOffsetClamp{args.factor, args.units, args.clamp});
        } else if constexpr (fn == CommandBufferSetRasterizerDiscard) {
            return Append(buffer, SetRasterizerDiscard{args.on});
        } else if constexpr (fn == CommandBufferSetDepthClamp) {
            return Append(buffer, SetDepthClamp{args.on});
        } else if constexpr (fn == CommandBufferSetProvokingVertexMode) {
            if (args.mode != 0 && args.mode != 1) {
                return Unsupported(fn);
            }
            return Append(
                buffer, SetProvokingVertex{args.mode == 1 ? ProvokingVertex::Last : ProvokingVertex::First});
        } else if constexpr (fn == CommandBufferSetPatchSize) {
            if (args.size < 1 || args.size > 32) {
                return Unsupported(fn);
            }
            return Append(buffer, SetPatchSize{static_cast<u32>(args.size)});
        } else if constexpr (fn == CommandBufferSetInnerTessellationLevels ||
                             fn == CommandBufferSetOuterTessellationLevels) {
            using Levels = std::conditional_t<fn == CommandBufferSetInnerTessellationLevels, SetInnerLevels,
                                              SetOuterLevels>;
            const auto address = args.levels.address;
            if (!address ||
                sizeof(Levels::values) - 1 > std::numeric_limits<decltype(address)>::max() - address) {
                return std::unexpected(Error::InvalidMemory);
            }
            const auto values = memory_.Read<decltype(Levels::values)>(address);
            if (!values) {
                return std::unexpected(Error::InvalidMemory);
            }
            return Append(buffer, Levels{*values});
        } else if constexpr (fn == CommandBufferSetPointSize) {
            if (!std::isfinite(args.size) || args.size <= 0) {
                return Unsupported(fn);
            }
            return Append(buffer, SetPointSize{args.size});
        } else if constexpr (fn == CommandBufferSetLineWidth) {
            if (!std::isfinite(args.width) || args.width <= 0) {
                return Unsupported(fn);
            }
            return Append(buffer, SetLineWidth{args.width});
        } else if constexpr (fn == CommandBufferDrawTexture) {
            const auto destination = memory_.Read<std::array<f32, 4>>(args.dst.address);
            const auto source = memory_.Read<std::array<f32, 4>>(args.src.address);
            if (!destination || !source) {
                return std::unexpected(Error::InvalidMemory);
            }
            return Append(buffer, DrawTexture{args.handle, *destination, *source});
        } else if constexpr (fn == CommandBufferDrawArrays) {
            return Append(buffer, DrawArrays{static_cast<i32>(args.prim), args.first, args.count});
        } else if constexpr (fn == CommandBufferDrawArraysInstanced) {
            const DrawArrays draw{static_cast<i32>(args.prim), args.first, args.count};
            return Append(buffer, DrawArraysInstanced{draw, args.base_instance, args.instances});
        } else if constexpr (fn == CommandBufferDrawElements) {
            return Append(buffer, DrawElements{static_cast<i32>(args.prim), static_cast<i32>(args.type),
                                               args.count, args.ib});
        } else if constexpr (fn == CommandBufferDrawElementsBaseVertex) {
            return Append(buffer,
                          DrawElementsBaseVertex{static_cast<i32>(args.prim), static_cast<i32>(args.type),
                                                 args.count, args.base_vertex, args.ib});
        } else if constexpr (fn == CommandBufferDrawElementsInstanced) {
            const DrawElementsBaseVertex draw{static_cast<i32>(args.prim), static_cast<i32>(args.type),
                                              args.count, args.base_vertex, args.ib};
            return Append(buffer, DrawElementsInstanced{draw, args.base_instance, args.instances});
        } else if constexpr (fn == CommandBufferDrawArraysIndirect ||
                             fn == CommandBufferDrawElementsIndirect ||
                             fn == CommandBufferMultiDrawArraysIndirectCount ||
                             fn == CommandBufferMultiDrawElementsIndirectCount) {
            DrawIndirect draw{static_cast<i32>(args.prim), args.ind};
            if constexpr (requires { args.ib; }) {
                draw.indices = DrawIndirect::Indices{static_cast<i32>(args.type), args.ib};
            }
            if constexpr (requires { args.max; }) {
                if (args.max <= 0) {
                    return 0;
                }
                draw.count = DrawIndirect::Count{args.count, args.max, args.stride};
            }
            return Append(buffer, draw);
        } else if constexpr (fn == CommandBufferSetDepthRange || fn == CommandBufferSetDepthRanges) {
            std::array<f32, 2> range;
            if constexpr (fn == CommandBufferSetDepthRanges) {
                if (args.first != 0 || args.n != 1) {
                    return Unsupported(fn);
                }
                const auto values = memory_.Read<std::array<f32, 2>>(args.ranges.address);
                if (!values) {
                    return std::unexpected(Error::InvalidMemory);
                }
                range = *values;
            } else {
                range = {args.n, args.f};
            }
            if (!(0 <= range[0] && range[0] <= 1 && 0 <= range[1] && range[1] <= 1)) {
                return Unsupported(fn);
            }
            return Append(buffer, SetViewportDepthRange{range});
        } else if constexpr (fn == CommandBufferSetDepthBounds) {
            if (!args.on) {
                return Append(buffer, SetDepthBounds{});
            }
            if (!(0 <= args.min && args.min <= args.max && args.max <= 1)) {
                return Unsupported(fn);
            }
            return Append(buffer, SetDepthBounds{std::array{args.min, args.max}});
        } else if constexpr (fn == CommandBufferSetConservativeRasterEnable) {
            return Append(buffer, SetConservative{args.on});
        } else if constexpr (fn == CommandBufferSetConservativeRasterDilate) {
            const auto value = args.dilate;
            const auto dilation = value > 0.5f    ? Dilation::ThreeQuarterPixel
                                  : value > 0.25f ? Dilation::HalfPixel
                                  : value > 0     ? Dilation::QuarterPixel
                                                  : Dilation::None;
            return Append(buffer, SetDilation{dilation});
        } else if constexpr (fn == CommandBufferSetSubpixelPrecisionBias) {
            if (args.x < 0 || args.x > 8 || args.y < 0 || args.y > 8) {
                return Unsupported(fn);
            }
            return Append(buffer, SetSubpixelBias{{static_cast<u8>(args.x), static_cast<u8>(args.y)}});
        } else if constexpr (fn == CommandBufferSetRenderEnable) {
            return Append(buffer, SetRenderEnable{args.on});
        } else if constexpr (fn == CommandBufferSetRenderEnableConditional) {
            const auto mode = static_cast<u32>(args.mode);
            if (mode > 1) {
                return Unsupported(fn);
            }
            return Append(buffer, SetRenderCondition{args.address, mode == 0});
        } else if constexpr (fn == CommandBufferSetPrimitiveRestart) {
            return Append(buffer, SetPrimitiveRestart{args.on ? std::optional{static_cast<u32>(args.index)}
                                                              : std::nullopt});
        } else if constexpr (fn == CommandBufferDispatchCompute) {
            return Append(buffer, DispatchCompute{args.x, args.y, args.z});
        } else if constexpr (fn == CommandBufferBarrier) {
            return Append(buffer, Barrier{args.bits});
        } else if constexpr (fn == CommandBufferResolveDepthBuffer) {
            return Append(buffer, ResolveDepthBuffer{});
        } else if constexpr (fn == CommandBufferSaveZCullData || fn == CommandBufferRestoreZCullData) {
            constexpr auto operation =
                fn == CommandBufferSaveZCullData ? ZCullTransfer::Save : ZCullTransfer::Restore;
            return Append(buffer, ZCullTransfer{operation, args.address, args.size});
        } else if constexpr (fn == CommandBufferResetCounter) {
            if (static_cast<Counter>(args.type) != Counter::SamplesPassed) {
                return Unsupported(fn);
            }
            return Append(buffer, ResetSamples{});
        } else if constexpr (fn == CommandBufferReportCounter) {
            const auto type = static_cast<Counter>(args.type);
            if (type != Counter::Timestamp && type != Counter::SamplesPassed) {
                return Unsupported(fn);
            }
            return Append(buffer, Report{args.address, type});
        } else if constexpr (fn == CommandBufferReportValue) {
            return Append(buffer, Report{args.address, args.value});
        } else if constexpr (fn == CommandBufferSignalEvent || fn == CommandBufferWaitEvent) {
            const auto mode = static_cast<u32>(args.mode);
            if (mode > 1) {
                return Unsupported(fn);
            }
            using Kind = EventCommand::Kind;
            auto kind = mode ? Kind::GreaterEqualWrap : Kind::Equal;
            if constexpr (fn == CommandBufferSignalEvent) {
                if (static_cast<i32>(args.location) != 2 || args.flags) {
                    return Unsupported(fn);
                }
                kind = mode ? Kind::Add : Kind::Write;
            }
            const auto* event = FindEvent(args.e.address);
            if (!event) {
                return std::unexpected(Error::InvalidObject);
            }
            return Append(buffer, EventCommand{kind, args.e.address, event->serial, args.value});
        } else if constexpr (fn == CommandBufferFenceSync || fn == CommandBufferWaitSync) {
            if constexpr (fn == CommandBufferFenceSync) {
                if (static_cast<i32>(args.condition) != 0 || args.flags) {
                    return Unsupported(fn);
                }
            }
            const auto* sync = FindSync(args.sync.address);
            if (!sync) {
                return std::unexpected(Error::InvalidObject);
            }
            constexpr auto kind =
                fn == CommandBufferFenceSync ? SyncCommand::Kind::Fence : SyncCommand::Kind::Wait;
            return Append(buffer, SyncCommand{kind, args.sync.address, sync->id});
        } else if constexpr (fn == CommandBufferSetRenderTargets) {
            if (args.n != 1 || (!args.depth.address && args.depth_view.address)) {
                return Unsupported(fn);
            }
            using Address = decltype(args.colors.address);
            const auto address = memory_.Read<Address>(args.colors.address);
            const auto view =
                args.views.address ? memory_.Read<Address>(args.views.address) : std::optional{Address{}};
            if (!address || !view) {
                return std::unexpected(Error::InvalidMemory);
            }
            auto color = Surface(fn, image_, *address, *view, Format::Rgba8Unorm);
            if (!color) {
                return std::unexpected(color.error());
            }
            SetRenderTargets targets{std::move(*color)};
            if (args.depth.address) {
                auto depth =
                    Surface(fn, image_, args.depth.address, args.depth_view.address, Format::D32Float);
                if (!depth) {
                    return std::unexpected(depth.error());
                }
                const auto& a = targets.color.value.storage;
                const auto& b = depth->value.storage;
                if (targets.color.value.samples != depth->value.samples ||
                    targets.color.value.extent != depth->value.extent ||
                    (a.pool == b.pool && a.offset < b.offset + b.size && b.offset < a.offset + a.size)) {
                    return Unsupported(fn);
                }
                targets.depth = std::move(*depth);
            }
            return Append(buffer, std::move(targets));
        } else if constexpr (fn == CommandBufferDiscardColor) {
            if (args.index != 0) {
                return Unsupported(fn);
            }
            return Append(buffer, DiscardTarget::Color);
        } else if constexpr (fn == CommandBufferDiscardDepthStencil) {
            return Append(buffer, DiscardTarget::DepthStencil);
        } else if constexpr (fn == CommandBufferSetViewports || fn == CommandBufferSetScissors) {
            if (args.first != 0 || args.n != 1) {
                return Unsupported(fn);
            }
            if constexpr (fn == CommandBufferSetViewports) {
                const auto bounds = memory_.Read<std::array<f32, 4>>(args.v.address);
                if (!bounds) {
                    return std::unexpected(Error::InvalidMemory);
                }
                const auto [x, y, w, h] = *bounds;
                if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(w) || !std::isfinite(h) ||
                    w <= 0 || h <= 0) {
                    return Unsupported(fn);
                }
                return Append(buffer, SetViewport{x, y, w, h, true});
            } else {
                const auto bounds = memory_.Read<std::array<i32, 4>>(args.rects.address);
                if (!bounds) {
                    return std::unexpected(Error::InvalidMemory);
                }
                const auto [x, y, w, h] = *bounds;
                if (w < 0 || h < 0) {
                    return Unsupported(fn);
                }
                return Append(buffer, SetScissor{{x, y, static_cast<u32>(w), static_cast<u32>(h)}});
            }
        } else if constexpr (fn == CommandBufferSetViewport || fn == CommandBufferSetScissor) {
            if (args.w < 0 || args.h < 0) {
                return Unsupported(fn);
            }
            if constexpr (fn == CommandBufferSetViewport) {
                return Append(buffer, SetViewport{static_cast<f32>(args.x), static_cast<f32>(args.y),
                                                  static_cast<f32>(args.w), static_cast<f32>(args.h)});
            } else {
                return Append(
                    buffer, SetScissor{{args.x, args.y, static_cast<u32>(args.w), static_cast<u32>(args.h)}});
            }
        } else if constexpr (fn == CommandBufferClearColor || fn == CommandBufferClearColori ||
                             fn == CommandBufferClearColorui || fn == CommandBufferClearTexture ||
                             fn == CommandBufferClearTexturei || fn == CommandBufferClearTextureui) {
            if (args.mask <= 0 || args.mask > 0xf || (fn == CommandBufferClearColor && args.mask != 0xf)) {
                return Unsupported(fn);
            }
            const auto rgba = ReadColor(memory_, args.rgba);
            if (!rgba) {
                return std::unexpected(Error::InvalidMemory);
            }
            const gpu::ClearColor color{0, *rgba, static_cast<u8>(args.mask)};
            if constexpr (fn == CommandBufferClearTexture || fn == CommandBufferClearTexturei ||
                          fn == CommandBufferClearTextureui) {
                auto image = Region(fn, memory_, image_, args.t.address, args.v.address, args.region.address);
                if (!image) {
                    return std::unexpected(image.error());
                }
                return Append(buffer, ClearTexture{std::move(*image), color});
            } else {
                if (args.index != 0) {
                    return Unsupported(fn);
                }
                return Append(buffer, color);
            }
        } else if constexpr (fn == CommandBufferClearBuffer) {
            if (!args.size || args.size % 4 || args.address % 4) {
                return Unsupported(fn);
            }
            return Append(buffer, ClearBuffer{args.address, args.size, args.value});
        } else if constexpr (fn == CommandBufferSetCopyRowStride || fn == CommandBufferSetCopyImageStride) {
            if (args.stride < 0 || args.stride > std::numeric_limits<i32>::max()) {
                return Unsupported(fn);
            }
            const auto stride = static_cast<u32>(args.stride);
            constexpr bool row = fn == CommandBufferSetCopyRowStride;
            using enum SetCopyStride::Kind;
            const auto result = Append(buffer, SetCopyStride{row ? Row : Image, stride});
            if (result) {
                (row ? buffer.row_stride : buffer.image_stride) = stride;
            }
            return result;
        } else if constexpr (fn == CommandBufferCopyBufferToBuffer) {
            if (args.flags || !args.size) {
                return Unsupported(fn);
            }
            return Append(buffer, CopyBuffers{args.src, args.dst, args.size});
        } else if constexpr (fn == CommandBufferCopyBufferToTexture ||
                             fn == CommandBufferCopyTextureToBuffer) {
            constexpr bool upload = fn == CommandBufferCopyBufferToTexture;
            if (args.flags & ~(upload ? 0 : kMirrorY)) {
                return Unsupported(fn);
            }
            auto image = Region(fn, memory_, image_, args.t.address, args.v.address, args.region.address);
            if (!image) {
                return std::unexpected(image.error());
            }
            using enum CopyBufferImage::Direction;
            if constexpr (upload) {
                return Append(buffer, CopyBufferImage{Upload, args.src, std::move(*image), false});
            } else {
                return Append(buffer,
                              CopyBufferImage{Readback, args.dst, std::move(*image), args.flags != 0});
            }
        } else if constexpr (fn == CommandBufferDownsample || fn == CommandBufferTiledDownsample ||
                             fn == CommandBufferDownsampleTextureView ||
                             fn == CommandBufferTiledDownsampleTextureView) {
            u64 sv{}, dv{};
            if constexpr (fn == CommandBufferDownsampleTextureView ||
                          fn == CommandBufferTiledDownsampleTextureView) {
                sv = args.sv.address;
                dv = args.dv.address;
            }
            auto copy = Downsample(fn, memory_, image_, args.s.address, sv, args.d.address, dv);
            if (!copy) {
                return std::unexpected(copy.error());
            }
            return Append(buffer, std::move(*copy));
        } else if constexpr (fn == CommandBufferCopyTextureToTexture) {
            if (args.flags & ~(kMirrorX | kMirrorY)) {
                return Unsupported(fn);
            }
            auto source = Region(fn, memory_, image_, args.s.address, args.sv.address, args.sr.address);
            if (!source) {
                return std::unexpected(source.error());
            }
            auto destination = Region(fn, memory_, image_, args.d.address, args.dv.address, args.dr.address);
            if (!destination) {
                return std::unexpected(destination.error());
            }
            if (source->value.region.width != destination->value.region.width ||
                source->value.region.height != destination->value.region.height) {
                return Unsupported(fn);
            }
            return Append(buffer, CopyImages{std::move(*source), std::move(*destination),
                                             (args.flags & kMirrorX) != 0, (args.flags & kMirrorY) != 0});
        } else if constexpr (fn == CommandBufferClearDepthStencil) {
            return Append(buffer,
                          ClearDepthStencil{args.depth, args.depth_mask, args.stencil, args.stencil_mask});
        } else if constexpr (fn == CommandBufferSetTexturePool || fn == CommandBufferSetSamplerPool) {
            constexpr auto kind =
                fn == CommandBufferSetTexturePool ? DescriptorKind::Texture : DescriptorKind::Sampler;
            const auto address = [&]() -> u64 {
                if constexpr (fn == CommandBufferSetTexturePool) {
                    return args.tp.address;
                } else {
                    return args.sp.address;
                }
            }();
            const auto range = FindDescriptors(kind, address);
            if (!range) {
                return std::unexpected(Error::InvalidObject);
            }
            return Append(buffer, SetDescriptorPool{kind, address, range->serial});
        } else if constexpr (fn == CommandBufferSetViewportSwizzles) {
            if (args.first != 0 || args.n != 1) {
                return Unsupported(fn);
            }
            const auto codes = memory_.Read<std::array<u32, 4>>(args.swizzles.address);
            if (!codes) {
                return std::unexpected(Error::InvalidMemory);
            }
            shader::ViewportSwizzle axes;
            for (std::size_t i = 0; i < axes.size(); ++i) {
                if ((*codes)[i] > static_cast<u32>(shader::ViewportAxis::NegativeW)) {
                    return Unsupported(fn);
                }
                axes[i] = static_cast<shader::ViewportAxis>((*codes)[i]);
            }
            return Append(buffer, SetViewportSwizzle{axes});
        } else if constexpr (fn == CommandBufferBindProgram) {
            const auto bind = program_(args.program.address, args.stages);
            if (!bind) {
                return bind.error() == Error::Unsupported ? Unsupported(fn) : std::unexpected(bind.error());
            }
            return Append(buffer, *bind);
        } else if constexpr (fn == CommandBufferSetProgramSubroutines) {
            if (args.first < 0 || args.n <= 0 || args.n > 16384 ||
                i64{args.first} + args.n - 1 > std::numeric_limits<i32>::max()) {
                return Unsupported(fn);
            }
            const auto values = args.values.address;
            constexpr auto last = std::numeric_limits<decltype(values)>::max();
            if (!values || values % alignof(i32) ||
                static_cast<u64>(args.n) * sizeof(i32) - 1 > last - values) {
                return std::unexpected(Error::InvalidMemory);
            }
            const auto checked = subroutines_(args.program.address, static_cast<u32>(args.stage));
            if (!checked) {
                return checked.error() == Error::Unsupported ? Unsupported(fn)
                                                             : std::unexpected(checked.error());
            }
        } else if constexpr (fn == CommandBufferBindTexture) {
            return Append(buffer, BindTexture{static_cast<i32>(args.stage), args.slot, args.handle});
        } else if constexpr (fn == CommandBufferBindTextures || fn == CommandBufferBindTexturesDeferred ||
                             fn == CommandBufferBindUniformBuffers ||
                             fn == CommandBufferBindUniformBuffersDeferred) {
            const auto address = [&] {
                if constexpr (fn == CommandBufferBindTextures || fn == CommandBufferBindTexturesDeferred) {
                    return args.handles.address;
                } else {
                    return args.ranges.address;
                }
            }();
            auto result = BindArray(buffer, fn, static_cast<i32>(args.stage), args.first, args.n, address);
            return !result && result.error() == Error::Unsupported ? Unsupported(fn) : result;
        } else if constexpr (fn == CommandBufferBindUniformBuffer || fn == CommandBufferBindStorageBuffer) {
            return Append(buffer, BindBuffer{static_cast<i32>(args.stage), args.index, args.address,
                                             args.size, fn == CommandBufferBindStorageBuffer});
        } else if constexpr (fn == CommandBufferUpdateUniformBuffer) {
            if (args.size > (64 << 20)) {
                return std::unexpected(Error::LimitExceeded);
            }
            const auto bytes = memory_.ReadBytes({args.data.address, args.size});
            if (bytes.size() != args.size || args.offset < 0 || args.size > args.buffer_size ||
                static_cast<u64>(args.offset) > args.buffer_size - args.size ||
                args.buffer_size > std::numeric_limits<u64>::max() - args.buffer ||
                args.size > std::numeric_limits<u32>::max() - 39) {
                return std::unexpected(Error::InvalidMemory);
            }
            return Append(buffer, UpdateUniform{args.buffer + static_cast<u64>(args.offset),
                                                {bytes.begin(), bytes.end()}});
        } else if constexpr (fn == CommandBufferCallCommands || fn == CommandBufferCopyCommands) {
            return Lists(buffer, args.handles.address, args.n, fn == CommandBufferCopyCommands);
        } else {
            static_assert(false, "NVN route has no handler");
        }
    }
    return 0;
}

template <class Word>
Result Recorder::Invoke(std::string_view name, const Frame<Word>& frame) {
    const auto fn = Resolve(name);
    if (!fn) {
        return std::unexpected(Error::UnknownFunction);
    }
    return Dispatch(*fn, frame, nullptr);
}

std::expected<void, Error> Recorder::InvokeA64(Function fn, Frame<u64>& frame) {
    if (static_cast<u16>(fn) >= kNames.size()) {
        return std::unexpected(Error::UnknownFunction);
    }
    return Dispatch(fn, frame, &frame.core[0]).transform([](u64) {});
}

template <class Word>
Result Recorder::Dispatch(Function fn, const Frame<Word>& frame, u64* x0) {
    if (refilling_ && fn != Function::CommandBufferAddCommandMemory &&
        fn != Function::CommandBufferAddControlMemory) {
        return std::unexpected(Error::InvalidState);
    }
    std::optional<Result> result;
    const auto route = [&]<class Narrow, class Wide>(Narrow, Wide) {
        static_assert(Narrow::kFunction == Wide::kFunction);
        using Binding = std::conditional_t<sizeof(Word) == 4, Narrow, Wide>;
        if (fn == Binding::kFunction) {
            Binding args{};
            if (!Binding::Decode(frame, args)) {
                result = std::unexpected(Error::ShortStack);
            } else {
                result = Execute(args);
                if (x0 && *result) {
                    ReturnA64<Wide>(*x0, **result);
                }
            }
        }
    };
    route(a32::MemoryPoolBuilderSetDefaults{}, a64::MemoryPoolBuilderSetDefaults{});
    route(a32::MemoryPoolBuilderSetDevice{}, a64::MemoryPoolBuilderSetDevice{});
    route(a32::MemoryPoolBuilderSetFlags{}, a64::MemoryPoolBuilderSetFlags{});
    route(a32::MemoryPoolBuilderSetStorage{}, a64::MemoryPoolBuilderSetStorage{});
    route(a32::MemoryPoolBuilderSetNativeHandleNVX{}, a64::MemoryPoolBuilderSetNativeHandleNVX{});
    route(a32::MemoryPoolBuilderGetDevice{}, a64::MemoryPoolBuilderGetDevice{});
    route(a32::MemoryPoolBuilderGetMemory{}, a64::MemoryPoolBuilderGetMemory{});
    route(a32::MemoryPoolBuilderGetSize{}, a64::MemoryPoolBuilderGetSize{});
    route(a32::MemoryPoolBuilderGetFlags{}, a64::MemoryPoolBuilderGetFlags{});
    route(a32::MemoryPoolInitialize{}, a64::MemoryPoolInitialize{});
    route(a32::MemoryPoolGetFlags{}, a64::MemoryPoolGetFlags{});
    route(a32::MemoryPoolGetSize{}, a64::MemoryPoolGetSize{});
    route(a32::MemoryPoolSetDebugLabel{}, a64::MemoryPoolSetDebugLabel{});
    route(a32::MemoryPoolFinalize{}, a64::MemoryPoolFinalize{});
    route(a32::DeviceFinalizeCommandHandle{}, a64::DeviceFinalizeCommandHandle{});
    route(a32::CommandBufferInitialize{}, a64::CommandBufferInitialize{});
    route(a32::CommandBufferFinalize{}, a64::CommandBufferFinalize{});
    route(a32::CommandBufferSetDebugLabel{}, a64::CommandBufferSetDebugLabel{});
    route(a32::CommandBufferAddCommandMemory{}, a64::CommandBufferAddCommandMemory{});
    route(a32::CommandBufferAddControlMemory{}, a64::CommandBufferAddControlMemory{});
    route(a32::CommandBufferGetCommandMemorySize{}, a64::CommandBufferGetCommandMemorySize{});
    route(a32::CommandBufferGetCommandMemoryFree{}, a64::CommandBufferGetCommandMemoryFree{});
    route(a32::CommandBufferGetCommandMemoryUsed{}, a64::CommandBufferGetCommandMemoryUsed{});
    route(a32::CommandBufferGetControlMemorySize{}, a64::CommandBufferGetControlMemorySize{});
    route(a32::CommandBufferGetControlMemoryFree{}, a64::CommandBufferGetControlMemoryFree{});
    route(a32::CommandBufferGetControlMemoryUsed{}, a64::CommandBufferGetControlMemoryUsed{});
    route(a32::CommandBufferSetMemoryCallback{}, a64::CommandBufferSetMemoryCallback{});
    route(a32::CommandBufferSetMemoryCallbackData{}, a64::CommandBufferSetMemoryCallbackData{});
    route(a32::CommandBufferGetMemoryCallback{}, a64::CommandBufferGetMemoryCallback{});
    route(a32::CommandBufferGetMemoryCallbackData{}, a64::CommandBufferGetMemoryCallbackData{});
    route(a32::CommandBufferSetCommandMemoryCallbackEnabled{},
          a64::CommandBufferSetCommandMemoryCallbackEnabled{});
    route(a32::CommandBufferSetControlMemoryCallbackEnabled{},
          a64::CommandBufferSetControlMemoryCallbackEnabled{});
    route(a32::CommandBufferBeginRecording{}, a64::CommandBufferBeginRecording{});
    route(a32::CommandBufferIsRecording{}, a64::CommandBufferIsRecording{});
    route(a32::CommandBufferEndRecording{}, a64::CommandBufferEndRecording{});
    route(a32::CommandBufferSetTiledCacheAction{}, a64::CommandBufferSetTiledCacheAction{});
    route(a32::CommandBufferSetTiledCacheTileSize{}, a64::CommandBufferSetTiledCacheTileSize{});
    route(a32::CommandBufferOverrideSubtileSize{}, a64::CommandBufferOverrideSubtileSize{});
    route(a32::CommandBufferSetColorReductionEnable{}, a64::CommandBufferSetColorReductionEnable{});
    route(a32::CommandBufferSetColorReductionThresholds{}, a64::CommandBufferSetColorReductionThresholds{});
    route(a32::CommandBufferSetStencilCullCriteria{}, a64::CommandBufferSetStencilCullCriteria{});
    route(a32::CommandBufferSetZCullZF32CompressionEnable{},
          a64::CommandBufferSetZCullZF32CompressionEnable{});
    route(a32::CommandBufferInsertDebugMarker{}, a64::CommandBufferInsertDebugMarker{});
    route(a32::CommandBufferInsertDebugMarkerDynamic{}, a64::CommandBufferInsertDebugMarkerDynamic{});
    route(a32::CommandBufferInsertDebugMarkerStatic{}, a64::CommandBufferInsertDebugMarkerStatic{});
    route(a32::CommandBufferPushDebugGroup{}, a64::CommandBufferPushDebugGroup{});
    route(a32::CommandBufferPushDebugGroupDynamic{}, a64::CommandBufferPushDebugGroupDynamic{});
    route(a32::CommandBufferPushDebugGroupStatic{}, a64::CommandBufferPushDebugGroupStatic{});
    route(a32::CommandBufferPopDebugGroup{}, a64::CommandBufferPopDebugGroup{});
    route(a32::CommandBufferPopDebugGroupId{}, a64::CommandBufferPopDebugGroupId{});
    route(a32::CommandBufferInsertCheckpointDynamic{}, a64::CommandBufferInsertCheckpointDynamic{});
    route(a32::CommandBufferInsertCheckpointStatic{}, a64::CommandBufferInsertCheckpointStatic{});
    route(a32::CommandBufferBindBlendState{}, a64::CommandBufferBindBlendState{});
    route(a32::CommandBufferSetAlphaRef{}, a64::CommandBufferSetAlphaRef{});
    route(a32::CommandBufferSetBlendColor{}, a64::CommandBufferSetBlendColor{});
    route(a32::CommandBufferBindColorState{}, a64::CommandBufferBindColorState{});
    route(a32::CommandBufferBindChannelMaskState{}, a64::CommandBufferBindChannelMaskState{});
    route(a32::CommandBufferBindMultisampleState{}, a64::CommandBufferBindMultisampleState{});
    route(a32::CommandBufferBindPolygonState{}, a64::CommandBufferBindPolygonState{});
    route(a32::CommandBufferSetRasterizerDiscard{}, a64::CommandBufferSetRasterizerDiscard{});
    route(a32::CommandBufferSetDepthClamp{}, a64::CommandBufferSetDepthClamp{});
    route(a32::CommandBufferSetProvokingVertexMode{}, a64::CommandBufferSetProvokingVertexMode{});
    route(a32::CommandBufferBindDepthStencilState{}, a64::CommandBufferBindDepthStencilState{});
    route(a32::CommandBufferSetStencilValueMask{}, a64::CommandBufferSetStencilValueMask{});
    route(a32::CommandBufferSetStencilMask{}, a64::CommandBufferSetStencilMask{});
    route(a32::CommandBufferSetStencilRef{}, a64::CommandBufferSetStencilRef{});
    route(a32::CommandBufferSetSampleMask{}, a64::CommandBufferSetSampleMask{});
    route(a32::CommandBufferSetPolygonOffsetClamp{}, a64::CommandBufferSetPolygonOffsetClamp{});
    route(a32::CommandBufferSetPointSize{}, a64::CommandBufferSetPointSize{});
    route(a32::CommandBufferSetPatchSize{}, a64::CommandBufferSetPatchSize{});
    route(a32::CommandBufferSetInnerTessellationLevels{}, a64::CommandBufferSetInnerTessellationLevels{});
    route(a32::CommandBufferSetOuterTessellationLevels{}, a64::CommandBufferSetOuterTessellationLevels{});
    route(a32::CommandBufferSetLineWidth{}, a64::CommandBufferSetLineWidth{});
    route(a32::CommandBufferSetDepthRange{}, a64::CommandBufferSetDepthRange{});
    route(a32::CommandBufferSetDepthRanges{}, a64::CommandBufferSetDepthRanges{});
    route(a32::CommandBufferSetDepthBounds{}, a64::CommandBufferSetDepthBounds{});
    route(a32::CommandBufferSetConservativeRasterEnable{}, a64::CommandBufferSetConservativeRasterEnable{});
    route(a32::CommandBufferSetConservativeRasterDilate{}, a64::CommandBufferSetConservativeRasterDilate{});
    route(a32::CommandBufferSetSubpixelPrecisionBias{}, a64::CommandBufferSetSubpixelPrecisionBias{});
    route(a32::CommandBufferBindVertexAttribState{}, a64::CommandBufferBindVertexAttribState{});
    route(a32::CommandBufferBindVertexStreamState{}, a64::CommandBufferBindVertexStreamState{});
    route(a32::CommandBufferBindVertexBuffer{}, a64::CommandBufferBindVertexBuffer{});
    route(a32::CommandBufferBindVertexBuffers{}, a64::CommandBufferBindVertexBuffers{});
    route(a32::CommandBufferBindTransformFeedbackBuffer{}, a64::CommandBufferBindTransformFeedbackBuffer{});
    route(a32::CommandBufferBindTransformFeedbackBuffers{}, a64::CommandBufferBindTransformFeedbackBuffers{});
    route(a32::CommandBufferBeginTransformFeedback{}, a64::CommandBufferBeginTransformFeedback{});
    route(a32::CommandBufferPauseTransformFeedback{}, a64::CommandBufferPauseTransformFeedback{});
    route(a32::CommandBufferResumeTransformFeedback{}, a64::CommandBufferResumeTransformFeedback{});
    route(a32::CommandBufferEndTransformFeedback{}, a64::CommandBufferEndTransformFeedback{});
    route(a32::CommandBufferDrawTransformFeedback{}, a64::CommandBufferDrawTransformFeedback{});
    route(a32::CommandBufferDrawTexture{}, a64::CommandBufferDrawTexture{});
    route(a32::CommandBufferDrawArrays{}, a64::CommandBufferDrawArrays{});
    route(a32::CommandBufferDrawElements{}, a64::CommandBufferDrawElements{});
    route(a32::CommandBufferDrawElementsBaseVertex{}, a64::CommandBufferDrawElementsBaseVertex{});
    route(a32::CommandBufferDrawArraysInstanced{}, a64::CommandBufferDrawArraysInstanced{});
    route(a32::CommandBufferDrawElementsInstanced{}, a64::CommandBufferDrawElementsInstanced{});
    route(a32::CommandBufferDrawArraysIndirect{}, a64::CommandBufferDrawArraysIndirect{});
    route(a32::CommandBufferDrawElementsIndirect{}, a64::CommandBufferDrawElementsIndirect{});
    route(a32::CommandBufferMultiDrawArraysIndirectCount{}, a64::CommandBufferMultiDrawArraysIndirectCount{});
    route(a32::CommandBufferMultiDrawElementsIndirectCount{},
          a64::CommandBufferMultiDrawElementsIndirectCount{});
    route(a32::CommandBufferSetViewportSwizzles{}, a64::CommandBufferSetViewportSwizzles{});
    route(a32::CommandBufferSetPrimitiveRestart{}, a64::CommandBufferSetPrimitiveRestart{});
    route(a32::CommandBufferSetRenderEnable{}, a64::CommandBufferSetRenderEnable{});
    route(a32::CommandBufferSetRenderEnableConditional{}, a64::CommandBufferSetRenderEnableConditional{});
    route(a32::CommandBufferDispatchCompute{}, a64::CommandBufferDispatchCompute{});
    route(a32::CommandBufferBarrier{}, a64::CommandBufferBarrier{});
    route(a32::CommandBufferResolveDepthBuffer{}, a64::CommandBufferResolveDepthBuffer{});
    route(a32::CommandBufferSaveZCullData{}, a64::CommandBufferSaveZCullData{});
    route(a32::CommandBufferRestoreZCullData{}, a64::CommandBufferRestoreZCullData{});
    route(a32::CommandBufferResetCounter{}, a64::CommandBufferResetCounter{});
    route(a32::CommandBufferReportCounter{}, a64::CommandBufferReportCounter{});
    route(a32::CommandBufferReportValue{}, a64::CommandBufferReportValue{});
    route(a32::CommandBufferSignalEvent{}, a64::CommandBufferSignalEvent{});
    route(a32::CommandBufferWaitEvent{}, a64::CommandBufferWaitEvent{});
    route(a32::CommandBufferFenceSync{}, a64::CommandBufferFenceSync{});
    route(a32::CommandBufferWaitSync{}, a64::CommandBufferWaitSync{});
    route(a32::CommandBufferSetRenderTargets{}, a64::CommandBufferSetRenderTargets{});
    route(a32::CommandBufferDiscardColor{}, a64::CommandBufferDiscardColor{});
    route(a32::CommandBufferDiscardDepthStencil{}, a64::CommandBufferDiscardDepthStencil{});
    route(a32::CommandBufferSetViewports{}, a64::CommandBufferSetViewports{});
    route(a32::CommandBufferSetScissors{}, a64::CommandBufferSetScissors{});
    route(a32::CommandBufferSetViewport{}, a64::CommandBufferSetViewport{});
    route(a32::CommandBufferSetScissor{}, a64::CommandBufferSetScissor{});
    route(a32::CommandBufferClearColor{}, a64::CommandBufferClearColor{});
    route(a32::CommandBufferClearColori{}, a64::CommandBufferClearColori{});
    route(a32::CommandBufferClearColorui{}, a64::CommandBufferClearColorui{});
    route(a32::CommandBufferClearTexture{}, a64::CommandBufferClearTexture{});
    route(a32::CommandBufferClearTexturei{}, a64::CommandBufferClearTexturei{});
    route(a32::CommandBufferClearTextureui{}, a64::CommandBufferClearTextureui{});
    route(a32::CommandBufferClearBuffer{}, a64::CommandBufferClearBuffer{});
    route(a32::CommandBufferCopyTextureToBuffer{}, a64::CommandBufferCopyTextureToBuffer{});
    route(a32::CommandBufferSetCopyRowStride{}, a64::CommandBufferSetCopyRowStride{});
    route(a32::CommandBufferGetCopyRowStride{}, a64::CommandBufferGetCopyRowStride{});
    route(a32::CommandBufferSetCopyImageStride{}, a64::CommandBufferSetCopyImageStride{});
    route(a32::CommandBufferGetCopyImageStride{}, a64::CommandBufferGetCopyImageStride{});
    route(a32::CommandBufferCopyBufferToBuffer{}, a64::CommandBufferCopyBufferToBuffer{});
    route(a32::CommandBufferCopyBufferToTexture{}, a64::CommandBufferCopyBufferToTexture{});
    route(a32::CommandBufferCopyTextureToTexture{}, a64::CommandBufferCopyTextureToTexture{});
    route(a32::CommandBufferDownsample{}, a64::CommandBufferDownsample{});
    route(a32::CommandBufferDownsampleTextureView{}, a64::CommandBufferDownsampleTextureView{});
    route(a32::CommandBufferTiledDownsample{}, a64::CommandBufferTiledDownsample{});
    route(a32::CommandBufferTiledDownsampleTextureView{}, a64::CommandBufferTiledDownsampleTextureView{});
    route(a32::CommandBufferClearDepthStencil{}, a64::CommandBufferClearDepthStencil{});
    if (program_) {
        route(a32::CommandBufferBindProgram{}, a64::CommandBufferBindProgram{});
    }
    if (subroutines_) {
        route(a32::CommandBufferSetProgramSubroutines{}, a64::CommandBufferSetProgramSubroutines{});
    }
    route(a32::CommandBufferBindTexture{}, a64::CommandBufferBindTexture{});
    route(a32::CommandBufferBindTextures{}, a64::CommandBufferBindTextures{});
    route(a32::CommandBufferBindTexturesDeferred{}, a64::CommandBufferBindTexturesDeferred{});
    route(a32::CommandBufferBindUniformBuffers{}, a64::CommandBufferBindUniformBuffers{});
    route(a32::CommandBufferBindUniformBuffersDeferred{}, a64::CommandBufferBindUniformBuffersDeferred{});
    route(a32::CommandBufferBindCoverageModulationTable{}, a64::CommandBufferBindCoverageModulationTable{});
    route(a32::CommandBufferSetShaderScratchMemory{}, a64::CommandBufferSetShaderScratchMemory{});
    route(a32::CommandBufferSetTexturePool{}, a64::CommandBufferSetTexturePool{});
    route(a32::CommandBufferSetSamplerPool{}, a64::CommandBufferSetSamplerPool{});
    route(a32::CommandBufferBindUniformBuffer{}, a64::CommandBufferBindUniformBuffer{});
    route(a32::CommandBufferBindStorageBuffer{}, a64::CommandBufferBindStorageBuffer{});
    route(a32::CommandBufferUpdateUniformBuffer{}, a64::CommandBufferUpdateUniformBuffer{});
    route(a32::CommandBufferCallCommands{}, a64::CommandBufferCallCommands{});
    route(a32::CommandBufferCopyCommands{}, a64::CommandBufferCopyCommands{});
    if (!result) {
        Unimplemented(kNames[static_cast<u16>(fn)]);
        return std::unexpected(Error::Unsupported);
    }
    return *result;
}

template Result Recorder::Invoke(std::string_view, const Frame<u32>&);
template Result Recorder::Invoke(std::string_view, const Frame<u64>&);

} // namespace lichii::gpu::nvn
