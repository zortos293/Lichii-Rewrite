// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// Ported from nxnative (MIT), Copyright (c) 2026 seedds: dm/gfx/nvn/hle_nvn.c
// Copyright (c) 2020 h1k421
#include "gpu/nvn/texture/texture.hpp"

#include <utility>

#include "gpu/nvn/api/bindings.hpp"
#include "gpu/nvn/recorder/return.hpp"
#include "gpu/nvn/texture/view.hpp"

namespace lichii::gpu::nvn {
namespace {

template <std::size_t N, class T>
Result Outputs(Memory memory, std::array<u64, N> addresses, std::array<T, N> values, bool present,
               bool optional = false) {
    std::array<std::span<std::byte>, N> outputs{};
    for (std::size_t i = 0; i < addresses.size(); ++i) {
        if (!optional || addresses[i]) {
            outputs[i] = memory.View({addresses[i], sizeof(u32)});
            if (outputs[i].empty()) {
                return std::unexpected(Error::InvalidMemory);
            }
        }
    }
    for (std::size_t i = 0; i < outputs.size(); ++i) {
        if (!outputs[i].empty()) {
            const u32 value = values[i];
            std::memcpy(outputs[i].data(), &value, sizeof(value));
        }
    }
    return present;
}

template <class Binding>
Result ViewCall(Memory memory, const Binding& args) {
    using enum Function;
    using V = TextureView;
    constexpr auto fn = Binding::kFunction;
    if constexpr (fn == TextureViewCompare) {
        const auto a = memory.Read<V>(args.a.address);
        const auto b = memory.Read<V>(args.b.address);
        if (!a || !b) {
            return std::unexpected(Error::InvalidMemory);
        }
        return *a == *b;
    } else {
        const auto address = args.v.address;
        auto view = fn == TextureViewSetDefaults ? std::optional{V{}} : memory.Read<V>(address);
        if (!view) {
            return std::unexpected(Error::InvalidMemory);
        }
        auto& v = *view;
        if constexpr (fn == TextureViewGetLevels) {
            return Outputs(memory, std::array{args.base.address, args.n.address},
                           std::array{v.level, v.levels}, v.Has(V::kLevels));
        } else if constexpr (fn == TextureViewGetLayers) {
            return Outputs(memory, std::array{args.min.address, args.n.address},
                           std::array{v.layer, v.layers}, v.Has(V::kLayers));
        } else if constexpr (fn == TextureViewGetFormat) {
            return Outputs(memory, std::array{args.format.address}, std::array{v.format}, v.Has(V::kFormat));
        } else if constexpr (fn == TextureViewGetTarget) {
            return Outputs(memory, std::array{args.target.address}, std::array{v.target}, v.Has(V::kTarget));
        } else if constexpr (fn == TextureViewGetSwizzle) {
            return Outputs(memory, {args.r.address, args.g.address, args.b.address, args.a.address},
                           v.swizzle, v.Has(V::kSwizzle));
        } else if constexpr (fn == TextureViewGetDepthStencilMode) {
            return Outputs(memory, std::array{args.mode.address}, std::array{u32{v.set} >> 6},
                           v.Has(V::kMode));
        } else if constexpr (fn == TextureViewSetLevels) {
            if (!std::in_range<u8>(args.base) || !std::in_range<u8>(args.n)) {
                return std::unexpected(Error::InvalidState);
            }
            v.level = static_cast<u8>(args.base);
            v.levels = static_cast<u8>(args.n);
            v.set |= V::kLevels;
        } else if constexpr (fn == TextureViewSetLayers) {
            if (!std::in_range<u16>(args.min) || !std::in_range<u16>(args.n)) {
                return std::unexpected(Error::InvalidState);
            }
            v.layer = static_cast<u16>(args.min);
            v.layers = static_cast<u16>(args.n);
            v.set |= V::kLayers;
        } else if constexpr (fn == TextureViewSetFormat) {
            if (!std::in_range<u16>(static_cast<i32>(args.format))) {
                return std::unexpected(Error::InvalidState);
            }
            v.format = static_cast<u16>(args.format);
            v.set |= V::kFormat;
        } else if constexpr (fn == TextureViewSetTarget) {
            if (!std::in_range<u8>(static_cast<i32>(args.target))) {
                return std::unexpected(Error::InvalidState);
            }
            v.target = static_cast<u8>(args.target);
            v.set |= V::kTarget;
        } else if constexpr (fn == TextureViewSetSwizzle) {
            const std::array channels{args.r, args.g, args.b, args.a};
            for (std::size_t i = 0; i < channels.size(); ++i) {
                if (static_cast<u32>(channels[i]) > 5) {
                    return std::unexpected(Error::InvalidState);
                }
                v.swizzle[i] = static_cast<u8>(channels[i]);
            }
            v.set |= V::kSwizzle;
        } else if constexpr (fn == TextureViewSetDepthStencilMode) {
            const auto mode = static_cast<u32>(args.mode);
            if (mode > 1) {
                return std::unexpected(Error::InvalidState);
            }
            v.set = static_cast<u8>((v.set & 0x3f) | V::kMode | (mode << 6));
        } else {
            static_assert(fn == TextureViewSetDefaults);
        }
        if (!memory.Write(address, v)) {
            return std::unexpected(Error::InvalidMemory);
        }
        return 0;
    }
}

} // namespace

const Textures::Texture* Textures::Find(u64 address) const {
    const auto it = textures_.find(address);
    if (it == textures_.end() || memory_.Read<u64>(address) != it->second.serial) {
        return nullptr;
    }
    return &it->second;
}

std::optional<Pinned<ImageView>> Textures::Image(u64 address) const {
    if (const auto* texture = Find(address)) {
        return texture->image;
    }
    return {};
}

Result Textures::Initialize(u64 address, const TextureBuilder& builder, const Pool& pool, u64 base,
                            Resources& resources) {
    if (textures_.contains(address) || builder.pool_id != pool.id ||
        builder.device != pool.description.device) {
        return std::unexpected(Error::InvalidObject);
    }
    if (builder.packaged_data || builder.depth_stencil || (builder.flags & TextureBuilder::kCompressible)) {
        return std::unexpected(Error::Unsupported);
    }
    auto storage = DescribeTexture(builder);
    if (!storage) {
        return std::unexpected(storage.error());
    }
    auto& image = storage->image;
    const auto size = image.storage.size;
    if (!pool.Slice(builder.offset, size)) {
        return 0;
    }
    const auto offset = static_cast<u64>(builder.offset);
    u64 gpu{};
    if (offset % storage->alignment || __builtin_add_overflow(base, offset, &gpu) ||
        gpu % storage->alignment) {
        return 0;
    }
    auto pin = resources.Buffer(gpu, size);
    if (!pin || !pin->owner || pin->value.pool != pool.id || pin->value.offset != offset ||
        pin->value.size != size) {
        return std::unexpected(Error::InvalidMemory);
    }
    image.storage = pin->value;
    if (!next_) {
        return std::unexpected(Error::LimitExceeded);
    }
    if (!memory_.Write(address, next_)) {
        return std::unexpected(Error::InvalidMemory);
    }
    textures_.emplace(address, Texture{next_++, builder, gpu, {image, std::move(pin->owner)}});
    return 1;
}

template <class Binding>
Result Textures::Execute(const Binding& args, const Recorder& recorder) {
    using enum Function;
    constexpr auto fn = Binding::kFunction;
    if constexpr (kNames[static_cast<u16>(fn)].starts_with("nvnTextureView")) {
        return ViewCall(memory_, args);
    } else if constexpr (fn == TextureCompare) {
        const auto* a = Find(args.a.address);
        const auto* b = Find(args.b.address);
        if (!a || !b) {
            return std::unexpected(Error::InvalidObject);
        }
        return a->gpu_address == b->gpu_address && a->builder == b->builder;
    } else if constexpr (fn == TextureBuilderSetDevice) {
        if (!memory_.Write(args.b.address, args.d.address)) {
            return std::unexpected(Error::InvalidMemory);
        }
    } else if constexpr (fn == TextureBuilderSetDefaults) {
        const auto device = memory_.Read<u64>(args.b.address);
        if (!device || !memory_.Write(args.b.address, TextureBuilder{.device = *device})) {
            return std::unexpected(Error::InvalidMemory);
        }
    } else {
        TextureBuilder b;
        if constexpr (requires { args.t; }) {
            const auto* texture = Find(args.t.address);
            if (!texture) {
                return std::unexpected(Error::InvalidObject);
            }
            if constexpr (fn == TextureFinalize) {
                if (!memory_.Write(args.t.address, u64{})) {
                    return std::unexpected(Error::InvalidMemory);
                }
                textures_.erase(args.t.address);
                return 0;
            } else if constexpr (fn == TextureSetDebugLabel || fn == TextureGetDebugID) {
                return 0;
            } else if constexpr (fn == TextureGetTextureAddress) {
                return texture->gpu_address;
            } else if constexpr (fn == TextureGetStorageSize) {
                return texture->image.value.storage.size;
            } else if constexpr (fn == TextureGetSwizzle) {
                return Outputs(memory_, {args.r.address, args.g.address, args.b.address, args.a.address},
                               texture->builder.swizzle, false, true);
            } else if constexpr (fn == TextureGetNvRmSurfaceNVX || requires { args.region; }) {
                const auto* pool = recorder.FindPool(texture->builder.pool);
                if (!pool || pool->id != texture->builder.pool_id) {
                    return std::unexpected(Error::InvalidObject);
                }
                if constexpr (fn == TextureGetNvRmSurfaceNVX) {
                    return NvRmSurface(*texture, *pool, args.surface.address);
                } else {
                    u64 data{};
                    i64 row{}, slice{};
                    if constexpr (requires { args.src; }) {
                        data = args.src.address;
                    } else if constexpr (requires { args.dst; }) {
                        data = args.dst.address;
                    }
                    if constexpr (requires { args.row; }) {
                        row = args.row;
                        slice = args.image;
                    }
                    return Texels(fn, *pool, args.t.address, args.v.address, args.region.address, data, row,
                                  slice);
                }
            }
            b = texture->builder;
        } else {
            const auto builder = memory_.Read<TextureBuilder>(args.b.address);
            if (!builder) {
                return std::unexpected(Error::InvalidMemory);
            }
            b = *builder;
            if constexpr (fn == TextureBuilderGetSwizzle) {
                return Outputs(memory_, {args.r.address, args.g.address, args.bl.address, args.a.address},
                               b.swizzle, false, true);
            } else if constexpr (fn == TextureBuilderGetPackagedTextureLayout) {
                if (!memory_.Write(args.layout.address, b.packaged_layout & 0xfffu)) {
                    return std::unexpected(Error::InvalidMemory);
                }
                return b.packaged_layout != 0;
            } else if constexpr (fn == TextureBuilderSetStorage) {
                const auto* pool = recorder.FindPool(args.pool.address);
                if (!pool) {
                    return std::unexpected(Error::InvalidObject);
                }
                b.pool = args.pool.address;
                b.pool_id = pool->id;
                b.offset = args.offset;
            } else if constexpr (fn == TextureBuilderSetSize1D || fn == TextureBuilderSetSize2D ||
                                 fn == TextureBuilderSetSize3D) {
                b.width = args.w;
                b.height = b.depth = 1;
                if constexpr (fn != TextureBuilderSetSize1D) {
                    b.height = args.h;
                }
                if constexpr (fn == TextureBuilderSetSize3D) {
                    b.depth = args.d;
                }
            } else if constexpr (fn == TextureBuilderSetSwizzle) {
                const std::array channels{args.r, args.g, args.bl, args.a};
                for (std::size_t i = 0; i < channels.size(); ++i) {
                    if (static_cast<u32>(channels[i]) > 5) {
                        return std::unexpected(Error::InvalidState);
                    }
                    b.swizzle[i] = static_cast<u8>(channels[i]);
                }
            } else if constexpr (fn == TextureBuilderSetPackagedTextureLayout) {
                b.packaged_layout = 0;
                if (args.layout.address) {
                    const auto layout = memory_.Read<u64>(args.layout.address);
                    if (!layout) {
                        return std::unexpected(Error::InvalidMemory);
                    }
                    b.packaged_layout = 0x1000 | (*layout & 0xfff);
                }
            } else if constexpr (fn == TextureBuilderSetPackagedTextureData) {
                b.packaged_data = args.data.address;
            } else if constexpr (fn == TextureBuilderSetGLTextureName) {
                b.gl_name = args.name;
            } else if constexpr (fn == TextureBuilderSetDepthStencilMode) {
                b.depth_stencil = static_cast<i32>(args.mode);
            } else if constexpr (fn == TextureBuilderSetFlags) {
                b.flags = args.flags;
            } else if constexpr (fn == TextureBuilderSetFormat) {
                b.format = static_cast<i32>(args.format);
            } else if constexpr (fn == TextureBuilderSetTarget) {
                b.target = static_cast<i32>(args.target);
            } else if constexpr (fn == TextureBuilderSetWidth) {
                b.width = args.w;
            } else if constexpr (fn == TextureBuilderSetHeight) {
                b.height = args.h;
            } else if constexpr (fn == TextureBuilderSetDepth) {
                b.depth = args.depth;
            } else if constexpr (fn == TextureBuilderSetSamples) {
                b.samples = args.samples;
            } else if constexpr (fn == TextureBuilderSetLevels) {
                b.levels = args.levels;
            } else if constexpr (fn == TextureBuilderSetStride) {
                b.stride = args.stride;
            }
        }
        if constexpr (fn == TextureBuilderGetStorageSize || fn == TextureBuilderGetStorageAlignment ||
                      fn == TextureBuilderGetRawStorageClass || fn == TextureGetRawStorageClass ||
                      fn == TextureBuilderGetStorageClass || fn == TextureGetStorageClass ||
                      fn == TextureBuilderGetZCullStorageSize || fn == TextureGetZCullStorageSize ||
                      fn == TextureBuilderGetSparseTileLayout || fn == TextureGetSparseTileLayout) {
            const auto storage = DescribeTexture(b);
            if (!storage) {
                return std::unexpected(storage.error());
            }
            if constexpr (fn == TextureBuilderGetStorageSize) {
                return storage->image.storage.size;
            } else if constexpr (fn == TextureBuilderGetStorageAlignment) {
                return storage->alignment;
            } else if constexpr (fn == TextureBuilderGetRawStorageClass || fn == TextureGetRawStorageClass) {
                return storage->kind ? 2 : 1;
            } else if constexpr (fn == TextureBuilderGetStorageClass || fn == TextureGetStorageClass) {
                return 0x100 | storage->kind;
            } else if constexpr (fn == TextureBuilderGetZCullStorageSize ||
                                 fn == TextureGetZCullStorageSize) {
                return storage->zcull;
            } else {
                if (!memory_.Write(args.layout.address, std::array<u32, 4>{})) {
                    return std::unexpected(Error::InvalidMemory);
                }
                return 0;
            }
        } else if constexpr (fn == TextureBuilderGetViewOffset || fn == TextureGetViewOffset) {
            if (!args.v.address) {
                return 0;
            }
            const auto view = memory_.Read<TextureView>(args.v.address);
            if (!view) {
                return std::unexpected(Error::InvalidMemory);
            }
            const auto storage = DescribeTexture(b);
            if (!storage) {
                return std::unexpected(storage.error());
            }
            const auto selection = view->Select(storage->image);
            if (!selection) {
                return std::unexpected(selection.error());
            }
            return selection->offset;
        } else if constexpr (fn == TextureBuilderGetDevice) {
            return b.device;
        } else if constexpr (fn == TextureBuilderGetFlags || fn == TextureGetFlags) {
            return b.flags;
        } else if constexpr (fn == TextureBuilderGetFormat || fn == TextureGetFormat) {
            return b.format;
        } else if constexpr (fn == TextureBuilderGetTarget || fn == TextureGetTarget) {
            return b.target;
        } else if constexpr (fn == TextureBuilderGetWidth || fn == TextureGetWidth) {
            return b.width;
        } else if constexpr (fn == TextureBuilderGetHeight || fn == TextureGetHeight) {
            return b.height;
        } else if constexpr (fn == TextureBuilderGetDepth || fn == TextureGetDepth) {
            return b.depth;
        } else if constexpr (fn == TextureBuilderGetSamples || fn == TextureGetSamples) {
            return b.samples;
        } else if constexpr (fn == TextureBuilderGetLevels || fn == TextureGetLevels) {
            return b.levels;
        } else if constexpr (fn == TextureBuilderGetStride || fn == TextureGetStride) {
            return b.stride;
        } else if constexpr (fn == TextureBuilderGetMemoryPool || fn == TextureGetMemoryPool) {
            return b.pool;
        } else if constexpr (fn == TextureBuilderGetMemoryOffset || fn == TextureGetMemoryOffset) {
            return b.offset;
        } else if constexpr (fn == TextureBuilderGetDepthStencilMode || fn == TextureGetDepthStencilMode) {
            return b.depth_stencil;
        } else if constexpr (fn == TextureBuilderGetGLTextureName) {
            return b.gl_name;
        } else if constexpr (fn == TextureBuilderGetPackagedTextureData) {
            return b.packaged_data;
        } else if constexpr (!requires { args.t; }) {
            if (!memory_.Write(args.b.address, b)) {
                return std::unexpected(Error::InvalidMemory);
            }
        }
    }
    return 0;
}

Result Textures::Invoke(Function fn, Frame<u64>& frame, const Recorder& recorder) {
    const auto route = [&]<class Binding>(Binding args) -> Result {
        if (!Binding::Decode(frame, args)) {
            return std::unexpected(Error::ShortStack);
        }
        auto result = Execute(args, recorder);
        if (result) {
            ReturnA64<Binding>(frame.core[0], *result);
        }
        return result;
    };
    using enum Function;
    switch (fn) {
    case TextureBuilderGetDepth:
        return route(a64::TextureBuilderGetDepth{});
    case TextureBuilderGetDepthStencilMode:
        return route(a64::TextureBuilderGetDepthStencilMode{});
    case TextureBuilderGetDevice:
        return route(a64::TextureBuilderGetDevice{});
    case TextureBuilderGetFlags:
        return route(a64::TextureBuilderGetFlags{});
    case TextureBuilderGetFormat:
        return route(a64::TextureBuilderGetFormat{});
    case TextureBuilderGetGLTextureName:
        return route(a64::TextureBuilderGetGLTextureName{});
    case TextureBuilderGetHeight:
        return route(a64::TextureBuilderGetHeight{});
    case TextureBuilderGetLevels:
        return route(a64::TextureBuilderGetLevels{});
    case TextureBuilderGetMemoryOffset:
        return route(a64::TextureBuilderGetMemoryOffset{});
    case TextureBuilderGetMemoryPool:
        return route(a64::TextureBuilderGetMemoryPool{});
    case TextureBuilderGetPackagedTextureData:
        return route(a64::TextureBuilderGetPackagedTextureData{});
    case TextureBuilderGetPackagedTextureLayout:
        return route(a64::TextureBuilderGetPackagedTextureLayout{});
    case TextureBuilderGetRawStorageClass:
        return route(a64::TextureBuilderGetRawStorageClass{});
    case TextureBuilderGetSamples:
        return route(a64::TextureBuilderGetSamples{});
    case TextureBuilderGetSparseTileLayout:
        return route(a64::TextureBuilderGetSparseTileLayout{});
    case TextureBuilderGetStorageAlignment:
        return route(a64::TextureBuilderGetStorageAlignment{});
    case TextureBuilderGetStorageClass:
        return route(a64::TextureBuilderGetStorageClass{});
    case TextureBuilderGetStorageSize:
        return route(a64::TextureBuilderGetStorageSize{});
    case TextureBuilderGetStride:
        return route(a64::TextureBuilderGetStride{});
    case TextureBuilderGetSwizzle:
        return route(a64::TextureBuilderGetSwizzle{});
    case TextureBuilderGetTarget:
        return route(a64::TextureBuilderGetTarget{});
    case TextureBuilderGetViewOffset:
        return route(a64::TextureBuilderGetViewOffset{});
    case TextureBuilderGetWidth:
        return route(a64::TextureBuilderGetWidth{});
    case TextureBuilderGetZCullStorageSize:
        return route(a64::TextureBuilderGetZCullStorageSize{});
    case TextureBuilderSetDefaults:
        return route(a64::TextureBuilderSetDefaults{});
    case TextureBuilderSetDepth:
        return route(a64::TextureBuilderSetDepth{});
    case TextureBuilderSetDepthStencilMode:
        return route(a64::TextureBuilderSetDepthStencilMode{});
    case TextureBuilderSetDevice:
        return route(a64::TextureBuilderSetDevice{});
    case TextureBuilderSetFlags:
        return route(a64::TextureBuilderSetFlags{});
    case TextureBuilderSetFormat:
        return route(a64::TextureBuilderSetFormat{});
    case TextureBuilderSetGLTextureName:
        return route(a64::TextureBuilderSetGLTextureName{});
    case TextureBuilderSetHeight:
        return route(a64::TextureBuilderSetHeight{});
    case TextureBuilderSetLevels:
        return route(a64::TextureBuilderSetLevels{});
    case TextureBuilderSetPackagedTextureData:
        return route(a64::TextureBuilderSetPackagedTextureData{});
    case TextureBuilderSetPackagedTextureLayout:
        return route(a64::TextureBuilderSetPackagedTextureLayout{});
    case TextureBuilderSetSamples:
        return route(a64::TextureBuilderSetSamples{});
    case TextureBuilderSetSize1D:
        return route(a64::TextureBuilderSetSize1D{});
    case TextureBuilderSetSize2D:
        return route(a64::TextureBuilderSetSize2D{});
    case TextureBuilderSetSize3D:
        return route(a64::TextureBuilderSetSize3D{});
    case TextureBuilderSetStorage:
        return route(a64::TextureBuilderSetStorage{});
    case TextureBuilderSetStride:
        return route(a64::TextureBuilderSetStride{});
    case TextureBuilderSetSwizzle:
        return route(a64::TextureBuilderSetSwizzle{});
    case TextureBuilderSetTarget:
        return route(a64::TextureBuilderSetTarget{});
    case TextureBuilderSetWidth:
        return route(a64::TextureBuilderSetWidth{});
    case TextureCompare:
        return route(a64::TextureCompare{});
    case TextureFinalize:
        return route(a64::TextureFinalize{});
    case TextureFlushTexels:
        return route(a64::TextureFlushTexels{});
    case TextureGetDepth:
        return route(a64::TextureGetDepth{});
    case TextureGetDepthStencilMode:
        return route(a64::TextureGetDepthStencilMode{});
    case TextureGetFlags:
        return route(a64::TextureGetFlags{});
    case TextureGetFormat:
        return route(a64::TextureGetFormat{});
    case TextureGetHeight:
        return route(a64::TextureGetHeight{});
    case TextureGetLevels:
        return route(a64::TextureGetLevels{});
    case TextureGetMemoryOffset:
        return route(a64::TextureGetMemoryOffset{});
    case TextureGetMemoryPool:
        return route(a64::TextureGetMemoryPool{});
    case TextureGetNvRmSurfaceNVX:
        return route(a64::TextureGetNvRmSurfaceNVX{});
    case TextureGetRawStorageClass:
        return route(a64::TextureGetRawStorageClass{});
    case TextureGetSamples:
        return route(a64::TextureGetSamples{});
    case TextureGetSparseTileLayout:
        return route(a64::TextureGetSparseTileLayout{});
    case TextureGetStorageClass:
        return route(a64::TextureGetStorageClass{});
    case TextureGetStorageSize:
        return route(a64::TextureGetStorageSize{});
    case TextureGetStride:
        return route(a64::TextureGetStride{});
    case TextureGetSwizzle:
        return route(a64::TextureGetSwizzle{});
    case TextureGetTarget:
        return route(a64::TextureGetTarget{});
    case TextureGetTextureAddress:
        return route(a64::TextureGetTextureAddress{});
    case TextureGetDebugID:
        return route(a64::TextureGetDebugID{});
    case TextureSetDebugLabel:
        return route(a64::TextureSetDebugLabel{});
    case TextureGetViewOffset:
        return route(a64::TextureGetViewOffset{});
    case TextureGetWidth:
        return route(a64::TextureGetWidth{});
    case TextureGetZCullStorageSize:
        return route(a64::TextureGetZCullStorageSize{});
    case TextureInvalidateTexels:
        return route(a64::TextureInvalidateTexels{});
    case TextureReadTexels:
        return route(a64::TextureReadTexels{});
    case TextureReadTexelsStrided:
        return route(a64::TextureReadTexelsStrided{});
    case TextureWriteTexels:
        return route(a64::TextureWriteTexels{});
    case TextureWriteTexelsStrided:
        return route(a64::TextureWriteTexelsStrided{});
    case TextureViewCompare:
        return route(a64::TextureViewCompare{});
    case TextureViewGetDepthStencilMode:
        return route(a64::TextureViewGetDepthStencilMode{});
    case TextureViewGetFormat:
        return route(a64::TextureViewGetFormat{});
    case TextureViewGetLayers:
        return route(a64::TextureViewGetLayers{});
    case TextureViewGetLevels:
        return route(a64::TextureViewGetLevels{});
    case TextureViewGetSwizzle:
        return route(a64::TextureViewGetSwizzle{});
    case TextureViewGetTarget:
        return route(a64::TextureViewGetTarget{});
    case TextureViewSetDefaults:
        return route(a64::TextureViewSetDefaults{});
    case TextureViewSetDepthStencilMode:
        return route(a64::TextureViewSetDepthStencilMode{});
    case TextureViewSetFormat:
        return route(a64::TextureViewSetFormat{});
    case TextureViewSetLayers:
        return route(a64::TextureViewSetLayers{});
    case TextureViewSetLevels:
        return route(a64::TextureViewSetLevels{});
    case TextureViewSetSwizzle:
        return route(a64::TextureViewSetSwizzle{});
    case TextureViewSetTarget:
        return route(a64::TextureViewSetTarget{});
    default:
        return std::unexpected(Error::Unsupported);
    }
}

} // namespace lichii::gpu::nvn
