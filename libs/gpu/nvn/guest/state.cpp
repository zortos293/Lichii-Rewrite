// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// Ported from nxnative (MIT), Copyright (c) 2026 seedds: dm/gfx/nvn/hle_nvn.c
// Ported from nxnative (MIT), Copyright (c) 2026 seedds: dm/gfx/nvn/nvn_obj.h
// NVN enum values: Copyright (c) 2020 h1k421 (MIT)
#include "gpu/nvn/guest/state.hpp"

#include <algorithm>
#include <bit>

#include "gpu/nvn/api/bindings.hpp"
#include "gpu/nvn/recorder/return.hpp"

namespace lichii::gpu::nvn {
namespace {

struct Field {
    u32 shift, width;

    constexpr u64 Mask() const { return (u64{1} << width) - 1; }
    constexpr u32 Get(u64 bits) const { return static_cast<u32>((bits >> shift) & Mask()); }
    constexpr u64 Encode(auto value) const { return (static_cast<u64>(value) & Mask()) << shift; }
    template <class Word>
    constexpr void Set(Word& bits, auto value) const {
        bits = static_cast<Word>((bits & ~(Mask() << shift)) | Encode(value));
    }
};

struct Multisample {
    u64 bits;
    std::array<u8, 16> locations;
};
static_assert(sizeof(Multisample) == 24);

struct Output {
    u64 address;
    u64 value;
    u64 size{sizeof(u32)};
};

template <std::size_t N>
Result Publish(Memory memory, const Output (&outputs)[N]) {
    std::array<std::span<std::byte>, N> views;
    for (std::size_t i = 0; i < N; ++i) {
        views[i] = memory.View({outputs[i].address, outputs[i].size});
        if (views[i].empty()) {
            return std::unexpected(Error::InvalidMemory);
        }
    }
    for (std::size_t i = 0; i < N; ++i) {
        std::memcpy(views[i].data(), &outputs[i].value, views[i].size());
    }
    return 0;
}

using Routes = std::array<StateCall, kNames.size()>;

template <class State>
struct Family {
    Routes& routes;

    template <class Binding, auto operation>
    constexpr void Bind() {
        routes[static_cast<u16>(Binding::kFunction)] = [](Memory memory,
                                                          Frame<u64>& frame) -> std::expected<void, Error> {
            Binding args{};
            if (!Binding::Decode(frame, args)) {
                return std::unexpected(Error::ShortStack);
            }
            auto state = memory.Read<State>(args.s.address);
            if (!state) {
                return std::unexpected(Error::InvalidMemory);
            }
            const Result result = operation(*state, args, memory);
            if (!result) {
                return std::unexpected(result.error());
            }
            ReturnA64<Binding>(frame.core[0], *result);
            return {};
        };
    }

    template <class Binding, auto edit>
    constexpr void Set() {
        Bind<Binding, [](State& state, const Binding& args, Memory memory) -> Result {
            edit(state, args);
            if (!memory.Write(args.s.address, state)) {
                return std::unexpected(Error::InvalidMemory);
            }
            return 0;
        }>();
    }

    template <class Binding, State initial>
    constexpr void Defaults() {
        Set<Binding, [](State& state, const auto&) { state = initial; }>();
    }

    static auto& Bits(auto& state) {
        if constexpr (std::is_same_v<State, Multisample>) {
            return state.bits;
        } else {
            return state;
        }
    }

    template <class Setter, class Getter, Field field, auto valid = [](u32) { return true; }>
    constexpr void Pair() {
        Set<Setter, [](State& state, const Setter& args) {
            const auto& [object, value] = args;
            if (valid(static_cast<u32>(value))) {
                field.Set(Bits(state), value);
            }
        }>();
        Bind<Getter, [](const State& state, const auto&, Memory) { return field.Get(Bits(state)); }>();
    }
};

using namespace a64;

constexpr void Blend(Routes& routes) {
    Family<u64> blend{routes};
    static constexpr Field src{3, 7}, dst{10, 7}, src_a{17, 7}, dst_a{24, 7}, rgb{31, 3}, alpha{34, 3};
    static constexpr Field normalized{43, 1}, premultiplied{46, 1};
    constexpr u64 defaults = src.Encode(2) | dst.Encode(1) | src_a.Encode(2) | dst_a.Encode(1) |
                             rgb.Encode(1) | alpha.Encode(1) | normalized.Encode(1) | premultiplied.Encode(1);
    blend.Defaults<BlendStateSetDefaults, defaults>();
    blend.Pair<BlendStateSetBlendTarget, BlendStateGetBlendTarget, Field{0, 3}>();
    blend.Pair<BlendStateSetAdvancedMode, BlendStateGetAdvancedMode, Field{37, 6}>();
    blend.Pair<BlendStateSetAdvancedOverlap, BlendStateGetAdvancedOverlap, Field{44, 2}>();
    blend.Pair<BlendStateSetAdvancedNormalizedDst, BlendStateGetAdvancedNormalizedDst, normalized>();
    blend.Pair<BlendStateSetAdvancedPremultipliedSrc, BlendStateGetAdvancedPremultipliedSrc, premultiplied>();
    blend.Set<BlendStateSetBlendFunc, [](u64& bits, const auto& a) {
        src.Set(bits, a.src_rgb);
        dst.Set(bits, a.dst_rgb);
        src_a.Set(bits, a.src_a);
        dst_a.Set(bits, a.dst_a);
    }>();
    blend.Bind<BlendStateGetBlendFunc, [](u64 bits, const auto& a, Memory memory) {
        return Publish(memory, {{a.src.address, src.Get(bits)},
                                {a.dst.address, dst.Get(bits)},
                                {a.src_a.address, src_a.Get(bits)},
                                {a.dst_a.address, dst_a.Get(bits)}});
    }>();
    blend.Set<BlendStateSetBlendEquation, [](u64& bits, const auto& a) {
        rgb.Set(bits, a.rgb);
        alpha.Set(bits, a.alpha);
    }>();
    blend.Bind<BlendStateGetBlendEquation, [](u64 bits, const auto& a, Memory memory) {
        return Publish(memory, {{a.rgb.address, rgb.Get(bits)}, {a.alpha.address, alpha.Get(bits)}});
    }>();
}

constexpr void Color(Routes& routes) {
    Family<u32> color{routes};
    color.Defaults<ColorStateSetDefaults, 0x8300>();
    color.Pair<ColorStateSetLogicOp, ColorStateGetLogicOp, Field{8, 4}>();
    color.Pair<ColorStateSetAlphaTest, ColorStateGetAlphaTest, Field{12, 4}>();
    color.Set<ColorStateSetBlendEnable, [](u32& bits, const auto& a) {
        if (const auto target = static_cast<u32>(a.i); target < 8) {
            Field{target, 1}.Set(bits, a.enable);
        }
    }>();
    color.Bind<ColorStateGetBlendEnable, [](u32 bits, const auto& a, Memory) {
        const auto target = static_cast<u32>(a.i);
        return target < 8 && Field{target, 1}.Get(bits);
    }>();
    color.Defaults<ChannelMaskStateSetDefaults, 0xffffffff>();
    color.Set<ChannelMaskStateSetChannelMask, [](u32& bits, const auto& a) {
        if (const auto target = static_cast<u32>(a.i); target < 8) {
            Field{4 * target, 4}.Set(bits, a.r | (a.g << 1) | (a.b << 2) | (a.a << 3));
        }
    }>();
    color.Bind<ChannelMaskStateGetChannelMask, [](u32 bits, const auto& a, Memory memory) {
        const auto target = static_cast<u32>(a.i);
        const u32 mask = target < 8 ? Field{4 * target, 4}.Get(bits) : 0;
        return Publish(memory, {{a.r.address, mask & 1, 1},
                                {a.g.address, (mask >> 1) & 1, 1},
                                {a.b.address, (mask >> 2) & 1, 1},
                                {a.a.address, (mask >> 3) & 1, 1}});
    }>();
}

struct Stencil {
    Field func, fail, depth_fail, pass;

    constexpr u64 Defaults() const {
        return func.Encode(8) | fail.Encode(1) | depth_fail.Encode(1) | pass.Encode(1);
    }
};
constexpr Stencil kFront{{7, 4}, {15, 4}, {19, 4}, {23, 4}};
constexpr Stencil kBack{{11, 4}, {27, 4}, {31, 4}, {35, 4}};

constexpr void Depth(Routes& routes) {
    Family<u64> depth{routes};
    constexpr Field write{1, 1}, func{2, 4};
    depth.Defaults<DepthStencilStateSetDefaults,
                   write.Encode(1) | func.Encode(2) | kFront.Defaults() | kBack.Defaults()>();
    depth.Pair<DepthStencilStateSetDepthTestEnable, DepthStencilStateGetDepthTestEnable, Field{0, 1}>();
    depth.Pair<DepthStencilStateSetDepthWriteEnable, DepthStencilStateGetDepthWriteEnable, write>();
    depth.Pair<DepthStencilStateSetDepthFunc, DepthStencilStateGetDepthFunc, func>();
    depth.Pair<DepthStencilStateSetStencilTestEnable, DepthStencilStateGetStencilTestEnable, Field{6, 1}>();
    depth.Set<DepthStencilStateSetStencilFunc, [](u64& bits, const auto& a) {
        const auto mask = static_cast<u32>(a.face);
        if (mask & 1) {
            kFront.func.Set(bits, a.func);
        }
        if (mask & 2) {
            kBack.func.Set(bits, a.func);
        }
    }>();
    depth.Bind<DepthStencilStateGetStencilFunc, [](u64 bits, const auto& a, Memory) {
        return (static_cast<u32>(a.face) == 2 ? kBack : kFront).func.Get(bits);
    }>();
    depth.Set<DepthStencilStateSetStencilOp, [](u64& bits, const auto& a) {
        const auto set = [&](Stencil face) {
            face.fail.Set(bits, a.fail);
            face.depth_fail.Set(bits, a.zfail);
            face.pass.Set(bits, a.zpass);
        };
        const auto mask = static_cast<u32>(a.face);
        if (mask & 1) {
            set(kFront);
        }
        if (mask & 2) {
            set(kBack);
        }
    }>();
    depth.Bind<DepthStencilStateGetStencilOp, [](u64 bits, const auto& a, Memory memory) {
        const auto face = static_cast<u32>(a.face) == 2 ? kBack : kFront;
        return Publish(memory, {{a.fail.address, face.fail.Get(bits)},
                                {a.zfail.address, face.depth_fail.Get(bits)},
                                {a.zpass.address, face.pass.Get(bits)}});
    }>();
}

constexpr Field kSamples{8, 8}, kRasterSamples{24, 8};

u8 Quantize(f32 value) {
    if (!(value >= 0)) {
        return 0;
    }
    return value < 0.9375f ? static_cast<u8>(value * 16 + 0.5f) : 15;
}

Result SetLocations(Multisample& state, const MultisampleStateSetSampleLocations& args, Memory memory) {
    const auto first = static_cast<u32>(args.first);
    const auto count = static_cast<u32>(args.n);
    if (first >= state.locations.size() || !count || count > state.locations.size() - first) {
        return 0;
    }
    using Point = std::array<f32, 2>;
    const auto xy = memory.ReadBytes({args.xy.address, count * sizeof(Point)});
    if (xy.empty()) {
        return std::unexpected(Error::InvalidMemory);
    }
    for (u32 i = 0; i < count; ++i) {
        Point point;
        std::memcpy(point.data(), xy.data() + i * sizeof(Point), sizeof(Point));
        state.locations[first + i] = static_cast<u8>(Quantize(point[0]) | (Quantize(point[1]) << 4));
    }
    if (!memory.Write(args.s.address, state)) {
        return std::unexpected(Error::InvalidMemory);
    }
    return 0;
}

Result Grid(const Multisample& state, const MultisampleStateGetSampleLocationsGrid& args, Memory memory) {
    const u32 count = std::max(kSamples.Get(state.bits), kRasterSamples.Get(state.bits));
    const auto grid = [&](u32 w, u32 h) {
        return Publish(memory, {{args.w.address, w}, {args.h.address, h}});
    };
    switch (count) {
    case 0:
    case 1:
        return grid(4, 4);
    case 2:
        return grid(2, 4);
    case 4:
        return grid(2, 2);
    case 8:
        return grid(1, 2);
    case 16:
        return grid(1, 1);
    default:
        return 0;
    }
}

constexpr void Sampling(Routes& routes) {
    Family<Multisample> ms{routes};
    constexpr auto defaults = [] {
        Multisample state{1 | (u64{1} << 48), {}};
        state.locations.fill(0x88);
        return state;
    }();
    ms.Defaults<MultisampleStateSetDefaults, defaults>();
    ms.Pair<MultisampleStateSetMultisampleEnable, MultisampleStateGetMultisampleEnable, Field{0, 8}>();
    ms.Pair<MultisampleStateSetSamples, MultisampleStateGetSamples, kSamples,
            [](u32 n) { return !n || (n <= 16 && std::has_single_bit(n)); }>();
    ms.Pair<MultisampleStateSetAlphaToCoverageEnable, MultisampleStateGetAlphaToCoverageEnable,
            Field{16, 8}>();
    ms.Pair<MultisampleStateSetRasterSamples, MultisampleStateGetRasterSamples, kRasterSamples,
            [](u32 n) { return !n || (n >= 2 && n <= 16 && std::has_single_bit(n)); }>();
    ms.Pair<MultisampleStateSetCoverageModulationMode, MultisampleStateGetCoverageModulationMode,
            Field{32, 8}, [](u32 mode) { return mode < 4; }>();
    ms.Pair<MultisampleStateSetCoverageToColorOutput, MultisampleStateGetCoverageToColorOutput, Field{40, 8},
            [](u32 output) { return output < 8; }>();
    ms.Pair<MultisampleStateSetAlphaToCoverageDither, MultisampleStateGetAlphaToCoverageDither,
            Field{48, 1}>();
    ms.Pair<MultisampleStateSetCoverageToColorEnable, MultisampleStateGetCoverageToColorEnable,
            Field{49, 1}>();
    ms.Pair<MultisampleStateSetSampleLocationsEnable, MultisampleStateGetSampleLocationsEnable,
            Field{50, 1}>();
    ms.Pair<MultisampleStateSetSampleLocationsGridEnable, MultisampleStateGetSampleLocationsGridEnable,
            Field{51, 1}>();
    ms.Pair<MultisampleStateSetCoverageTruncationEnable, MultisampleStateGetCoverageTruncationEnable,
            Field{52, 1}>();
    ms.Bind<MultisampleStateSetSampleLocations, SetLocations>();
    ms.Bind<MultisampleStateGetSampleLocationsGrid, Grid>();
}

constexpr void Vertex(Routes& routes) {
    Family<u32> polygon{routes};
    polygon.Defaults<PolygonStateSetDefaults, 0x14>();
    polygon.Pair<PolygonStateSetCullFace, PolygonStateGetCullFace, Field{0, 2}>();
    polygon.Pair<PolygonStateSetFrontFace, PolygonStateGetFrontFace, Field{2, 1}>();
    polygon.Pair<PolygonStateSetPolygonMode, PolygonStateGetPolygonMode, Field{3, 2}>();
    polygon.Pair<PolygonStateSetPolygonOffsetEnables, PolygonStateGetPolygonOffsetEnables, Field{5, 3}>();
    Family<u32> attrib{routes};
    static constexpr Field format{0, 8}, offset{8, 19};
    attrib.Defaults<VertexAttribStateSetDefaults, 0>();
    attrib.Pair<VertexAttribStateSetStreamIndex, VertexAttribStateGetStreamIndex, Field{27, 5}>();
    attrib.Set<VertexAttribStateSetFormat, [](u32& bits, const auto& a) {
        format.Set(bits, a.format);
        offset.Set(bits, a.offset);
    }>();
    attrib.Bind<VertexAttribStateGetFormat, [](u32 bits, const auto& a, Memory memory) {
        return Publish(memory, {{a.format.address, format.Get(bits)},
                                {a.offset.address, offset.Get(bits), sizeof(i64)}});
    }>();
    Family<u64> stream{routes};
    stream.Defaults<VertexStreamStateSetDefaults, 0>();
    stream.Pair<VertexStreamStateSetStride, VertexStreamStateGetStride, Field{0, 32}>();
    stream.Pair<VertexStreamStateSetDivisor, VertexStreamStateGetDivisor, Field{32, 32}>();
}

} // namespace

StateCall FindStateCall(Function fn) {
    static constexpr auto calls = [] {
        Routes routes{};
        Blend(routes);
        Color(routes);
        Depth(routes);
        Sampling(routes);
        Vertex(routes);
        return routes;
    }();
    const auto index = static_cast<u16>(fn);
    return index < calls.size() ? calls[index] : nullptr;
}

} // namespace lichii::gpu::nvn
