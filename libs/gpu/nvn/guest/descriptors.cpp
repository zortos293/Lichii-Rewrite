// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// Copyright (c) 2026 seedds
// Copyright (C) 2018-2020 fincs
// Copyright (c) 2020 h1k421
#include "gpu/nvn/guest/guest.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <utility>

#include "gpu/nvn/api/bindings.hpp"
#include "gpu/nvn/recorder/return.hpp"

namespace lichii::gpu::nvn {
namespace {

static_assert(sizeof(DescriptorWords) == 32);

std::optional<SamplerAddress> AddressMode(u8 mode) {
    switch (mode) {
    case 1:
        return SamplerAddress::Repeat;
    case 5:
        return SamplerAddress::ClampToBorder;
    case 6:
        return SamplerAddress::MirroredRepeat;
    case 7:
        return SamplerAddress::ClampToEdge;
    default:
        return {};
    }
}

DescriptorValue Describe(const SamplerState& state) {
    const auto u = AddressMode(state.wrap_s), v = AddressMode(state.wrap_t), w = AddressMode(state.wrap_r);
    if (!u || !v || !w || state.compare_mode || state.reduction || state.anisotropy != 1 ||
        state.lod_snap != 0) {
        return {};
    }
    constexpr std::array kMips{SamplerMipFilter::None, SamplerMipFilter::Nearest, SamplerMipFilter::Linear};
    const auto border = std::bit_cast<std::array<f32, 4>>(state.border);
    if (!std::ranges::all_of(border, [](f32 channel) { return std::isfinite(channel); })) {
        return {};
    }
    return SamplerDescription{(state.min_filter & 1) ? SamplerFilter::Linear : SamplerFilter::Nearest,
                              state.mag_filter ? SamplerFilter::Linear : SamplerFilter::Nearest,
                              kMips[state.min_filter / 2],
                              *u,
                              *v,
                              *w,
                              state.lod_min,
                              state.lod_max,
                              state.lod_bias,
                              border};
}

u32 Srgb8(u32 bits) {
    const auto value = std::bit_cast<f32>(bits);
    if (!(value > 0)) {
        return 0;
    }
    if (value >= 1) {
        return 255;
    }
    const auto encoded = value <= 0.0031308f ? 12.92f * value : 1.055f * std::pow(value, 1.f / 2.4f) - 0.055f;
    return static_cast<u32>(encoded * 255 + 0.5f);
}

DescriptorWords EncodeSampler(const SamplerState& s) {
    constexpr std::array<u32, 8> kWrap{4, 0, 7, 5, 6, 3, 1, 2};
    constexpr std::array<u32, 16> kAnisotropy{0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 6, 6, 7};
    const auto aniso = kAnisotropy[static_cast<u32>(s.anisotropy + 0.5f) - 1];
    const auto bias = static_cast<i32>(std::clamp(s.lod_bias, -15.f, 15.f) * 256);
    const auto lod = [](f32 value) { return static_cast<u32>(std::clamp(value, 0.f, 15.f) * 256); };
    const u32 min = 1 + (s.min_filter & 1u), mip = 1 + s.min_filter / 2u;
    return {
        kWrap[s.wrap_s] | kWrap[s.wrap_t] << 3 | kWrap[s.wrap_r] << 6 | u32{s.compare_mode} << 9 |
            (s.compare_func - 1u) << 10 | 1u << 13 | 1u << 14 | 1u << 17 | aniso << 20,
        (s.mag_filter + 1u) | min << 4 | mip << 6 | 1u << 8 | 1u << 9 | u32{s.reduction} << 10 |
            (static_cast<u32>(bias) & 0x1fff) << 12,
        lod(s.lod_min) | lod(s.lod_max) << 12 | Srgb8(s.border[0]) << 24,
        Srgb8(s.border[1]) << 12 | Srgb8(s.border[2]) << 20,
        s.border[0],
        s.border[1],
        s.border[2],
        s.border[3],
    };
}

} // namespace

const Guest::DescriptorPool* Guest::FindDescriptors(DescriptorKind kind, u64 address, bool finalize) const {
    const auto it = descriptor_pools_.find(address);
    if (it == descriptor_pools_.end() || it->second.kind != kind ||
        memory_.Read<DescriptorPool::Header>(address) != it->second.header) {
        return nullptr;
    }
    const auto& dp = it->second;
    if (!finalize) {
        const auto* pool = recorder_.FindPool(dp.pool);
        if (!pool || pool->id != dp.id || !Device(pool->description.device)) {
            return nullptr;
        }
    }
    return &dp;
}

Result Guest::InitializeDescriptors(DescriptorPool::Kind kind, u64 address, u64 backing, i64 offset,
                                    i32 count) {
    using Kind = DescriptorPool::Kind;
    const auto* pool = recorder_.FindPool(backing);
    if (!pool || !Device(pool->description.device)) {
        return std::unexpected(Error::InvalidObject);
    }
    if (descriptor_pools_.contains(address)) {
        return std::unexpected(Error::InvalidState);
    }
    const auto limit = kind == Kind::Sampler ? kMaxSamplerDescriptors : kMaxTextureDescriptors;
    constexpr i32 kNoCpuOrGpuAccess = 1 | 8;
    if (count < 1 || count > limit || !std::in_range<u32>(offset) || offset % 32 ||
        (pool->description.flags & kNoCpuOrGpuAccess)) {
        return 0;
    }
    const auto range = pool->Slice(offset, static_cast<u64>(count) * sizeof(DescriptorWords));
    if (!range ||
        (address < range->address + range->size &&
         (address >= range->address || range->address - address < sizeof(DescriptorPool::Header)))) {
        return 0;
    }
    if (!next_descriptor_pool_) {
        return std::unexpected(Error::LimitExceeded);
    }
    const DescriptorPool::Header header{next_descriptor_pool_, static_cast<u32>(offset), count};
    const auto storage = memory_.View(*range);
    if (storage.empty() || !memory_.Write(address, header)) {
        return std::unexpected(Error::InvalidMemory);
    }
    if (kind == Kind::Sampler && count >= 2) {
        SamplerState reserved{.wrap_s = 7, .wrap_t = 7, .wrap_r = 7};
        for (u32 i = 0; i < 2; ++i) {
            reserved.anisotropy = static_cast<f32>(i + 1);
            if (!resources_.Register(pool->id, header.offset + i * sizeof(DescriptorWords),
                                     EncodeSampler(reserved), Describe(reserved), header.serial)) {
                return std::unexpected(Error::InvalidMemory);
            }
        }
    }
    descriptor_pools_.emplace(address, DescriptorPool{header, kind, backing, pool->id});
    ++next_descriptor_pool_;
    return 1;
}

template <class Binding>
Result Guest::DescriptorCall(const Binding& args) {
    using enum Function;
    using Kind = DescriptorPool::Kind;
    constexpr auto fn = Binding::kFunction;
    constexpr auto kind =
        requires { args.sp; } || fn == SamplerPoolSetDebugLabel ? Kind::Sampler : Kind::Texture;
    const auto address = [&] {
        if constexpr (fn == TexturePoolSetDebugLabel || fn == SamplerPoolSetDebugLabel) {
            return args.o.address;
        } else if constexpr (kind == Kind::Sampler) {
            return args.sp.address;
        } else {
            return args.tp.address;
        }
    }();

    if constexpr (fn == TexturePoolInitialize || fn == SamplerPoolInitialize) {
        return InitializeDescriptors(kind, address, args.pool.address, args.offset, args.count);
    } else {
        constexpr bool finalize = fn == TexturePoolFinalize || fn == SamplerPoolFinalize;
        const auto* found = FindDescriptors(kind, address, finalize);
        if (!found) {
            return std::unexpected(Error::InvalidObject);
        }
        if constexpr (finalize) {
            if (!memory_.Write(address, DescriptorPool::Header{})) {
                return std::unexpected(Error::InvalidMemory);
            }
            descriptor_pools_.erase(address);
            return 0;
        }
        const auto& dp = *found;
        if constexpr (fn == TexturePoolSetDebugLabel || fn == SamplerPoolSetDebugLabel) {
            return 0;
        } else if constexpr (fn == TexturePoolGetMemoryPool || fn == SamplerPoolGetMemoryPool) {
            return dp.pool;
        } else if constexpr (fn == TexturePoolGetMemoryOffset || fn == SamplerPoolGetMemoryOffset) {
            return dp.header.offset;
        } else if constexpr (fn == TexturePoolGetSize || fn == SamplerPoolGetSize) {
            return static_cast<u32>(dp.header.count);
        } else if constexpr (requires { args.id; }) {
            if (args.id < 0 || args.id >= dp.header.count) {
                return std::unexpected(Error::InvalidMemory);
            }
            DescriptorWords words;
            DescriptorValue value;
            if constexpr (fn == SamplerPoolRegisterSampler) {
                const auto* sampler = FindSampler(args.s.address);
                if (!sampler) {
                    return std::unexpected(Error::InvalidObject);
                }
                words = EncodeSampler(sampler->state);
                value = Describe(sampler->state);
            } else if constexpr (fn == SamplerPoolRegisterSamplerBuilder) {
                const auto state = ReadSamplerBuilder(args.b.address);
                if (!state) {
                    return std::unexpected(state.error());
                }
                words = EncodeSampler(*state);
                value = Describe(*state);
            } else {
                static_assert(fn == TexturePoolRegisterTexture || fn == TexturePoolRegisterImage);
                const auto tic = textures_.Descriptor(args.t.address, args.v.address,
                                                      fn == TexturePoolRegisterImage, recorder_);
                if (!tic) {
                    return std::unexpected(tic.error());
                }
                words = tic->words;
                if (tic->sampled) {
                    value = *tic->sampled;
                }
            }
            const auto offset = dp.header.offset + static_cast<u64>(args.id) * sizeof(words);
            if (!resources_.Register(dp.id, offset, words, value)) {
                return std::unexpected(Error::InvalidMemory);
            }
            return 0;
        }
    }
}

Outcome Guest::InvokeDescriptor(Function fn, Frame<u64>& frame) {
    const auto route = [&]<class Binding>(Binding args) -> Outcome {
        if (!Binding::Decode(frame, args)) {
            return std::unexpected(Error::ShortStack);
        }
        const auto result = DescriptorCall(args);
        if (!result) {
            return std::unexpected(result.error());
        }
        ReturnA64<Binding>(frame.core[0], *result);
        return {};
    };
    using enum Function;
    switch (fn) {
    case TexturePoolInitialize:
        return route(a64::TexturePoolInitialize{});
    case TexturePoolFinalize:
        return route(a64::TexturePoolFinalize{});
    case TexturePoolSetDebugLabel:
        return route(a64::TexturePoolSetDebugLabel{});
    case TexturePoolGetSize:
        return route(a64::TexturePoolGetSize{});
    case TexturePoolGetMemoryPool:
        return route(a64::TexturePoolGetMemoryPool{});
    case TexturePoolGetMemoryOffset:
        return route(a64::TexturePoolGetMemoryOffset{});
    case TexturePoolRegisterTexture:
        return route(a64::TexturePoolRegisterTexture{});
    case TexturePoolRegisterImage:
        return route(a64::TexturePoolRegisterImage{});
    case SamplerPoolInitialize:
        return route(a64::SamplerPoolInitialize{});
    case SamplerPoolFinalize:
        return route(a64::SamplerPoolFinalize{});
    case SamplerPoolSetDebugLabel:
        return route(a64::SamplerPoolSetDebugLabel{});
    case SamplerPoolGetSize:
        return route(a64::SamplerPoolGetSize{});
    case SamplerPoolGetMemoryPool:
        return route(a64::SamplerPoolGetMemoryPool{});
    case SamplerPoolGetMemoryOffset:
        return route(a64::SamplerPoolGetMemoryOffset{});
    case SamplerPoolRegisterSampler:
        return route(a64::SamplerPoolRegisterSampler{});
    case SamplerPoolRegisterSamplerBuilder:
        return route(a64::SamplerPoolRegisterSamplerBuilder{});
    default:
        return std::unexpected(Error::Unsupported);
    }
}

} // namespace lichii::gpu::nvn
