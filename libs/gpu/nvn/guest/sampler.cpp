// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// Ported from nxnative (MIT), Copyright (c) 2026 seedds: dm/gfx/nvn/hle_nvn.c
// NVN enum values: Copyright (c) 2020 h1k421 (MIT)
#include "gpu/nvn/guest/guest.hpp"

#include <bit>
#include <cmath>

#include "gpu/nvn/api/bindings.hpp"
#include "gpu/nvn/recorder/return.hpp"

namespace lichii::gpu::nvn {
namespace {

constexpr u32 kSamplerMagic = 0x504d53;

bool Valid(const SamplerState& s) {
    return s.min_filter <= 5 && s.mag_filter <= 1 && s.wrap_s <= 7 && s.wrap_t <= 7 && s.wrap_r <= 7 &&
           s.compare_mode <= 1 && s.compare_func >= 1 && s.compare_func <= 8 && s.reduction <= 2 &&
           std::isfinite(s.lod_min) && std::isfinite(s.lod_max) && s.lod_min <= s.lod_max &&
           std::isfinite(s.lod_bias) && std::isfinite(s.lod_snap) && s.anisotropy >= 1 && s.anisotropy <= 16;
}

u8 Selector(auto value) {
    const auto word = static_cast<u32>(value);
    return word <= 255 ? static_cast<u8>(word) : 255;
}

template <std::size_t N>
Result Outputs(Memory memory, std::array<u64, N> addresses, std::array<u32, N> values) {
    std::array<std::span<std::byte>, N> views;
    for (std::size_t i = 0; i < N; ++i) {
        views[i] = memory.View({addresses[i], sizeof(u32)});
        if (views[i].empty()) {
            return std::unexpected(Error::InvalidMemory);
        }
    }
    for (std::size_t i = 0; i < N; ++i) {
        std::memcpy(views[i].data(), &values[i], sizeof(u32));
    }
    return 0;
}

template <class Binding>
Result Query(Memory memory, const Binding& args, const SamplerState& s) {
    using enum Function;
    constexpr auto fn = Binding::kFunction;
    if constexpr (fn == SamplerBuilderGetMinMagFilter || fn == SamplerGetMinMagFilter) {
        return Outputs<2>(memory, {args.min.address, args.mag.address}, {s.min_filter, s.mag_filter});
    } else if constexpr (fn == SamplerBuilderGetWrapMode || fn == SamplerGetWrapMode) {
        return Outputs<3>(memory, {args.ws.address, args.wt.address, args.wr.address},
                          {s.wrap_s, s.wrap_t, s.wrap_r});
    } else if constexpr (fn == SamplerBuilderGetCompare || fn == SamplerGetCompare) {
        return Outputs<2>(memory, {args.mode.address, args.func.address}, {s.compare_mode, s.compare_func});
    } else if constexpr (fn == SamplerBuilderGetLodClamp || fn == SamplerGetLodClamp) {
        return Outputs<2>(memory, {args.min.address, args.max.address},
                          {std::bit_cast<u32>(s.lod_min), std::bit_cast<u32>(s.lod_max)});
    } else if constexpr (fn == SamplerBuilderGetLodBias || fn == SamplerGetLodBias) {
        return std::bit_cast<u32>(s.lod_bias);
    } else if constexpr (fn == SamplerBuilderGetLodSnap) {
        return std::bit_cast<u32>(s.lod_snap);
    } else if constexpr (fn == SamplerBuilderGetMaxAnisotropy || fn == SamplerGetMaxAnisotropy) {
        return std::bit_cast<u32>(s.anisotropy);
    } else if constexpr (fn == SamplerBuilderGetReductionFilter || fn == SamplerGetReductionFilter) {
        return s.reduction;
    } else if constexpr (requires { args.rgba; }) {
        if (!memory.Write(args.rgba.address, s.border)) {
            return std::unexpected(Error::InvalidMemory);
        }
        return 0;
    } else {
        static_assert(false, "NVN sampler query has no handler");
    }
}

} // namespace

const Sampler* Guest::FindSampler(u64 address) const {
    const auto it = samplers_.find(address);
    if (it == samplers_.end() || !Device(device_.address)) {
        return nullptr;
    }
    const auto bytes = memory_.ReadBytes({address, sizeof(Sampler)});
    if (bytes.empty() || std::memcmp(bytes.data(), &it->second, sizeof(Sampler)) != 0) {
        return nullptr;
    }
    return &it->second;
}

std::expected<SamplerState, Error> Guest::ReadSamplerBuilder(u64 address) const {
    const auto builder = memory_.Read<SamplerBuilder>(address);
    if (!builder) {
        return std::unexpected(Error::InvalidMemory);
    }
    if (builder->device_generation != device_generation_ || !Device(device_.address)) {
        return std::unexpected(Error::InvalidObject);
    }
    if (!Valid(builder->state)) {
        return std::unexpected(Error::Unsupported);
    }
    return builder->state;
}

template <class Binding>
Result Guest::SamplerCall(const Binding& args) {
    using enum Function;
    constexpr auto fn = Binding::kFunction;
    if constexpr (fn == SamplerCompare) {
        const auto* a = FindSampler(args.a.address);
        const auto* b = FindSampler(args.b.address);
        if (!a || !b) {
            return std::unexpected(Error::InvalidObject);
        }
        return a->state == b->state;
    } else if constexpr (fn == SamplerInitialize) {
        const auto state = ReadSamplerBuilder(args.b.address);
        if (!state) {
            return std::unexpected(state.error());
        }
        if (samplers_.contains(args.s.address)) {
            return std::unexpected(Error::InvalidState);
        }
        const Sampler sampler{kSamplerMagic, *state};
        if (!memory_.Write(args.s.address, sampler)) {
            return std::unexpected(Error::InvalidMemory);
        }
        samplers_.emplace(args.s.address, sampler);
        return 1;
    } else if constexpr (requires { args.b; }) {
        auto builder = memory_.Read<SamplerBuilder>(args.b.address);
        if (!builder) {
            return std::unexpected(Error::InvalidMemory);
        }
        auto& s = builder->state;
        if constexpr (fn == SamplerBuilderSetDevice) {
            if (!Device(args.d.address)) {
                return std::unexpected(Error::InvalidObject);
            }
            builder->device_generation = device_generation_;
        } else if constexpr (fn == SamplerBuilderSetDefaults) {
            s = {};
            if (!device_.address || builder->device_generation != device_generation_) {
                builder->device_generation = 0;
            }
        } else if constexpr (fn == SamplerBuilderGetDevice) {
            if (!builder->device_generation) {
                return 0;
            }
            if (builder->device_generation != device_generation_ || !Device(device_.address)) {
                return std::unexpected(Error::InvalidObject);
            }
            return device_.address;
        } else if constexpr (fn == SamplerBuilderSetMinMagFilter) {
            s.min_filter = Selector(args.min);
            s.mag_filter = Selector(args.mag);
        } else if constexpr (fn == SamplerBuilderSetWrapMode) {
            s.wrap_s = Selector(args.s);
            s.wrap_t = Selector(args.t);
            s.wrap_r = Selector(args.r);
        } else if constexpr (fn == SamplerBuilderSetCompare) {
            s.compare_mode = Selector(args.mode);
            s.compare_func = Selector(args.func);
        } else if constexpr (fn == SamplerBuilderSetReductionFilter) {
            s.reduction = Selector(args.filter);
        } else if constexpr (fn == SamplerBuilderSetLodClamp) {
            s.lod_min = args.min;
            s.lod_max = args.max;
        } else if constexpr (fn == SamplerBuilderSetLodBias) {
            s.lod_bias = args.bias;
        } else if constexpr (fn == SamplerBuilderSetLodSnap) {
            s.lod_snap = args.snap;
        } else if constexpr (fn == SamplerBuilderSetMaxAnisotropy) {
            s.anisotropy = args.anisotropy;
        } else if constexpr (requires { args.color; }) {
            const auto border = memory_.Read<decltype(s.border)>(args.color.address);
            if (!border) {
                return std::unexpected(Error::InvalidMemory);
            }
            s.border = *border;
        } else {
            return Query(memory_, args, s);
        }
        if (fn != SamplerBuilderSetDevice && !Valid(s)) {
            return std::unexpected(Error::Unsupported);
        }
        if (!memory_.Write(args.b.address, *builder)) {
            return std::unexpected(Error::InvalidMemory);
        }
        return 0;
    } else {
        const auto* sampler = FindSampler(args.s.address);
        if (!sampler) {
            return std::unexpected(Error::InvalidObject);
        }
        if constexpr (fn == SamplerFinalize) {
            if (!memory_.Write(args.s.address, u32{})) {
                return std::unexpected(Error::InvalidMemory);
            }
            samplers_.erase(args.s.address);
            return 0;
        } else if constexpr (fn == SamplerGetDebugID || fn == SamplerSetDebugLabel) {
            return 0;
        } else {
            return Query(memory_, args, sampler->state);
        }
    }
}

Outcome Guest::InvokeSampler(Function fn, Frame<u64>& frame) {
    const auto route = [&]<class Binding>(Binding args) -> Outcome {
        if (!Binding::Decode(frame, args)) {
            return std::unexpected(Error::ShortStack);
        }
        const auto result = SamplerCall(args);
        if (!result) {
            return std::unexpected(result.error());
        }
        using Return = typename std::function<typename Binding::Signature>::result_type;
        if constexpr (std::is_same_v<Return, f32>) {
            frame.fp[0] = std::bit_cast<f32>(static_cast<u32>(*result));
        } else {
            ReturnA64<Binding>(frame.core[0], *result);
        }
        return {};
    };
    using enum Function;
    switch (fn) {
    case SamplerBuilderSetDevice:
        return route(a64::SamplerBuilderSetDevice{});
    case SamplerBuilderSetDefaults:
        return route(a64::SamplerBuilderSetDefaults{});
    case SamplerBuilderSetMinMagFilter:
        return route(a64::SamplerBuilderSetMinMagFilter{});
    case SamplerBuilderSetWrapMode:
        return route(a64::SamplerBuilderSetWrapMode{});
    case SamplerBuilderSetCompare:
        return route(a64::SamplerBuilderSetCompare{});
    case SamplerBuilderSetReductionFilter:
        return route(a64::SamplerBuilderSetReductionFilter{});
    case SamplerBuilderSetLodClamp:
        return route(a64::SamplerBuilderSetLodClamp{});
    case SamplerBuilderSetLodBias:
        return route(a64::SamplerBuilderSetLodBias{});
    case SamplerBuilderSetLodSnap:
        return route(a64::SamplerBuilderSetLodSnap{});
    case SamplerBuilderSetMaxAnisotropy:
        return route(a64::SamplerBuilderSetMaxAnisotropy{});
    case SamplerBuilderSetBorderColor:
        return route(a64::SamplerBuilderSetBorderColor{});
    case SamplerBuilderSetBorderColori:
        return route(a64::SamplerBuilderSetBorderColori{});
    case SamplerBuilderSetBorderColorui:
        return route(a64::SamplerBuilderSetBorderColorui{});
    case SamplerBuilderGetDevice:
        return route(a64::SamplerBuilderGetDevice{});
    case SamplerBuilderGetMinMagFilter:
        return route(a64::SamplerBuilderGetMinMagFilter{});
    case SamplerBuilderGetWrapMode:
        return route(a64::SamplerBuilderGetWrapMode{});
    case SamplerBuilderGetCompare:
        return route(a64::SamplerBuilderGetCompare{});
    case SamplerBuilderGetReductionFilter:
        return route(a64::SamplerBuilderGetReductionFilter{});
    case SamplerBuilderGetLodClamp:
        return route(a64::SamplerBuilderGetLodClamp{});
    case SamplerBuilderGetLodBias:
        return route(a64::SamplerBuilderGetLodBias{});
    case SamplerBuilderGetLodSnap:
        return route(a64::SamplerBuilderGetLodSnap{});
    case SamplerBuilderGetMaxAnisotropy:
        return route(a64::SamplerBuilderGetMaxAnisotropy{});
    case SamplerBuilderGetBorderColor:
        return route(a64::SamplerBuilderGetBorderColor{});
    case SamplerBuilderGetBorderColori:
        return route(a64::SamplerBuilderGetBorderColori{});
    case SamplerBuilderGetBorderColorui:
        return route(a64::SamplerBuilderGetBorderColorui{});
    case SamplerInitialize:
        return route(a64::SamplerInitialize{});
    case SamplerCompare:
        return route(a64::SamplerCompare{});
    case SamplerFinalize:
        return route(a64::SamplerFinalize{});
    case SamplerGetDebugID:
        return route(a64::SamplerGetDebugID{});
    case SamplerSetDebugLabel:
        return route(a64::SamplerSetDebugLabel{});
    case SamplerGetMinMagFilter:
        return route(a64::SamplerGetMinMagFilter{});
    case SamplerGetWrapMode:
        return route(a64::SamplerGetWrapMode{});
    case SamplerGetCompare:
        return route(a64::SamplerGetCompare{});
    case SamplerGetReductionFilter:
        return route(a64::SamplerGetReductionFilter{});
    case SamplerGetLodClamp:
        return route(a64::SamplerGetLodClamp{});
    case SamplerGetLodBias:
        return route(a64::SamplerGetLodBias{});
    case SamplerGetMaxAnisotropy:
        return route(a64::SamplerGetMaxAnisotropy{});
    case SamplerGetBorderColor:
        return route(a64::SamplerGetBorderColor{});
    case SamplerGetBorderColori:
        return route(a64::SamplerGetBorderColori{});
    case SamplerGetBorderColorui:
        return route(a64::SamplerGetBorderColorui{});
    default:
        return std::unexpected(Error::Unsupported);
    }
}

} // namespace lichii::gpu::nvn
