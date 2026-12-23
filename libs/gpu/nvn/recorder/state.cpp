// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// Ported from nxnative (MIT), Copyright (c) 2026 seedds: dm/gfx/nvn/nvn_obj.h
// NVN enum values: Copyright (c) 2020 h1k421 (MIT)
#include "gpu/nvn/recorder/recorder.hpp"

#include <algorithm>
#include <limits>

#include "gpu/nvn/api/bindings.hpp"

namespace lichii::gpu::nvn {
namespace {

using Snapshot = std::expected<Command, Error>;
constexpr auto kUnsupported = std::unexpected(Error::Unsupported);
static_assert(sizeof(StreamLayout) == 8 && sizeof(VertexRange) == 16);

u32 Field(u64 bits, u32 shift, u32 width) {
    return static_cast<u32>(bits >> shift) & ((1u << width) - 1);
}

std::optional<BlendFactor> Factor(u32 value) {
    using enum BlendFactor;
    constexpr std::array standard{Zero,     One,         SrcColor, InvSrcColor, SrcAlpha,        InvSrcAlpha,
                                  DstAlpha, InvDstAlpha, DstColor, InvDstColor, SrcAlphaSaturate};
    constexpr std::array dual{Src1Color, InvSrc1Color, Src1Alpha, InvSrc1Alpha};
    constexpr std::array constant{ConstantColor, InvConstantColor, ConstantAlpha, InvConstantAlpha};
    if (value - 1 < standard.size()) {
        return standard[value - 1];
    }
    if (value - 0x10 < dual.size()) {
        return dual[value - 0x10];
    }
    if (value - 0x61 < constant.size()) {
        return constant[value - 0x61];
    }
    return {};
}

Snapshot Blend(u64 bits) {
    if (Field(bits, 0, 3) || Field(bits, 37, 6)) {
        return kUnsupported;
    }
    const auto equation = [&](u32 shift, u32 op) -> std::optional<BlendEquation> {
        const auto src = Factor(Field(bits, shift, 7));
        const auto dst = Factor(Field(bits, shift + 7, 7));
        if (!src || !dst || !op || op > 5) {
            return {};
        }
        return BlendEquation{*src, *dst, static_cast<BlendOp>(op - 1)};
    };
    const auto color = equation(3, Field(bits, 31, 3));
    const auto alpha = equation(17, Field(bits, 34, 3));
    if (!color || !alpha) {
        return kUnsupported;
    }
    return BindBlend{*color, *alpha};
}

Snapshot Depth(u64 bits) {
    for (u32 shift : {2u, 7u, 11u, 15u, 19u, 23u, 27u, 31u, 35u}) {
        const auto value = Field(bits, shift, 4);
        if (!value || value > 8) {
            return kUnsupported;
        }
    }
    const auto compare = [&](u32 shift) { return static_cast<Compare>(Field(bits, shift, 4) - 1); };
    const auto op = [&](u32 shift) { return static_cast<StencilOp>(Field(bits, shift, 4) - 1); };
    DepthStencil state{};
    if (Field(bits, 0, 1)) {
        state.depth_test = compare(2);
    }
    state.depth_write = Field(bits, 1, 1);
    state.stencil_test = Field(bits, 6, 1);
    state.front = {compare(7), op(15), op(19), op(23)};
    state.back = {compare(11), op(27), op(31), op(35)};
    return BindDepthStencil{state};
}

Snapshot Sampling(u64 bits) {
    const auto enabled = Field(bits, 0, 8);
    const auto samples = Field(bits, 8, 8);
    const auto coverage = Field(bits, 16, 8);
    const bool dither = Field(bits, 48, 1);
    const auto raster_samples = Field(bits, 24, 8);
    const auto modulation = Field(bits, 32, 8);
    if (enabled > 1 || (samples > 1 && samples != 4) || coverage > 1 || raster_samples || modulation ||
        (coverage && dither) || Field(bits, 49, 4)) {
        return kUnsupported;
    }
    return BindMultisample{coverage != 0, enabled != 0, samples};
}

Format VertexFormat(u32 value) {
    using enum Format;
    switch (value) {
    case 0x01:
        return R8Unorm;
    case 0x0a:
        return R32Float;
    case 0x0b:
        return R32Uint;
    case 0x0c:
        return R32Sint;
    case 0x0d:
        return Rg8Unorm;
    case 0x16:
        return Rg32Float;
    case 0x22:
        return Rgb32Float;
    case 0x25:
        return Rgba8Unorm;
    case 0x26:
        return Rgba8Snorm;
    case 0x27:
        return Rgba8Uint;
    case 0x28:
        return Rgba8Sint;
    case 0x29:
        return Rgba16Float;
    case 0x2c:
        return Rgba16Uint;
    case 0x2d:
        return Rgba16Sint;
    case 0x2e:
        return Rgba32Float;
    case 0x2f:
        return Rgba32Uint;
    case 0x30:
        return Rgba32Sint;
    default:
        return Undefined;
    }
}

Snapshot Attributes(std::span<const u32> words) {
    BindAttributes bind;
    for (u32 i = 0; i < words.size(); ++i) {
        const auto bits = words[i];
        const auto code = Field(bits, 0, 8);
        if (!code) {
            continue;
        }
        const auto format = VertexFormat(code);
        const auto stream = Field(bits, 27, 5);
        if (format == Format::Undefined || stream >= 16) {
            return kUnsupported;
        }
        bind.attributes.push_back({i, stream, Field(bits, 8, 19), format});
    }
    return bind;
}

template <class T>
std::expected<std::vector<T>, Error> Array(Memory memory, u64 address, i32 count, i32 limit) {
    if (count < 0 || count > limit) {
        return kUnsupported;
    }
    std::vector<T> values(static_cast<u32>(count));
    if (count) {
        const auto bytes = memory.ReadBytes({address, values.size() * sizeof(T)});
        if (bytes.empty()) {
            return std::unexpected(Error::InvalidMemory);
        }
        std::memcpy(values.data(), bytes.data(), bytes.size());
    }
    return values;
}

} // namespace

Result Recorder::BindArray(Buffer& buffer, Function fn, i32 stage, i32 first, i32 count, u64 address) {
    using enum Function;
    const bool textures = fn == CommandBufferBindTextures || fn == CommandBufferBindTexturesDeferred;
    const i32 limit = textures ? 32 : 14;
    if (stage < 0 || stage > 5 || first < 0 || first > limit || count < 0 || count > limit - first) {
        return kUnsupported;
    }
    if (!count && !textures) {
        return 0;
    }
    if (fn == CommandBufferBindTexturesDeferred || fn == CommandBufferBindUniformBuffersDeferred) {
        const auto size = static_cast<u64>(count) * (textures ? sizeof(u64) : sizeof(VertexRange));
        if (count && (!address || address > std::numeric_limits<u64>::max() - size)) {
            return std::unexpected(Error::InvalidMemory);
        }
        return Append(buffer, DeferredBindings{stage, first, textures, {address, size}});
    }
    if (textures) {
        auto handles = Array<u64>(memory_, address, count, limit - first);
        if (!handles) {
            return std::unexpected(handles.error());
        }
        return Append(buffer, BindTextures{stage, first, std::move(*handles)});
    }
    auto ranges = Array<VertexRange>(memory_, address, count, limit - first);
    if (!ranges) {
        return std::unexpected(ranges.error());
    }
    for (const auto& range : *ranges) {
        auto result = Append(buffer, BindBuffer{stage, first++, range.address, range.size, false, true});
        if (!result) {
            return result;
        }
    }
    return 0;
}

std::expected<Command, Error> Recorder::ReadState(Function fn, u64 address, i32 count, i32 first) const {
    using enum Function;
    switch (fn) {
    case CommandBufferBindCoverageModulationTable: {
        if (!address) {
            return BindCoverage{};
        }
        const auto entries = memory_.Read<std::array<f32, 16>>(address);
        if (!entries) {
            return std::unexpected(Error::InvalidMemory);
        }
        BindCoverage table;
        std::ranges::transform(*entries, table.values.emplace().begin(), [](f32 value) -> u8 {
            return !(value > 0) ? 0 : value >= 1 ? 16 : static_cast<u8>(value * 16 + 0.5f);
        });
        return table;
    }
    case CommandBufferBindVertexAttribState:
        return Array<u32>(memory_, address, count, 32).and_then([](const auto& words) {
            return Attributes(words);
        });
    case CommandBufferBindVertexStreamState:
        return Array<StreamLayout>(memory_, address, count, 16).transform([](auto streams) -> Command {
            return BindStreams{std::move(streams)};
        });
    case CommandBufferBindVertexBuffers:
        if (first < 0 || first > 16) {
            return kUnsupported;
        }
        return Array<VertexRange>(memory_, address, count, 16 - first)
            .transform([first](auto ranges) -> Command {
                return BindVertexBuffers{static_cast<u32>(first), std::move(ranges), false};
            });
    default:
        break;
    }
    u64 size = 4;
    if (fn == CommandBufferBindMultisampleState) {
        size = 24;
    } else if (fn == CommandBufferBindBlendState || fn == CommandBufferBindDepthStencilState) {
        size = 8;
    }
    const auto bytes = memory_.ReadBytes({address, size});
    if (bytes.empty()) {
        return std::unexpected(Error::InvalidMemory);
    }
    u64 bits{};
    std::memcpy(&bits, bytes.data(), std::min(size, u64{sizeof(bits)}));
    switch (fn) {
    case CommandBufferBindBlendState:
        return Blend(bits);
    case CommandBufferBindColorState: {
        const auto comparison = Field(bits, 12, 4);
        if (Field(bits, 8, 4) != 3 || !comparison || comparison > 8) {
            return kUnsupported;
        }
        return BindColor{(bits & 1) != 0, static_cast<Compare>(comparison - 1)};
    }
    case CommandBufferBindChannelMaskState:
        return BindChannelMask{static_cast<u8>(bits & 15)};
    case CommandBufferBindMultisampleState:
        return Sampling(bits);
    case CommandBufferBindPolygonState: {
        constexpr std::array modes{PolygonMode::Point, PolygonMode::Line, PolygonMode::Fill};
        const auto mode = Field(bits, 3, 2);
        if (mode >= modes.size()) {
            return kUnsupported;
        }
        return BindPolygon{modes[mode], static_cast<Cull>(Field(bits, 0, 2)), !Field(bits, 2, 1),
                           (Field(bits, 5, 3) & (1u << mode)) != 0};
    }
    case CommandBufferBindDepthStencilState:
        return Depth(bits);
    default:
        return kUnsupported;
    }
}

} // namespace lichii::gpu::nvn
