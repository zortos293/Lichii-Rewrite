// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Amberlith contributors
// Copyright 2026 the ScarletNX contributors
#pragma once

#include "gpu/nvn/guest/machine.test.hpp"

namespace lichii::gpu::nvn::test {

template <class Backend>
struct GraphicsFixture {
    static constexpr u64 kProgram = kData + 0xb000, kPairs = kProgram + 0x100, kShaders = kPool + 0x400;
    static constexpr u64 kControl = kData + 0x9000;
    static constexpr u64 kSchedule = 0x001fbc00fde007ef, kExit = 0xe30000000007000f;
    GuestMachine<Backend> m;

    static constexpr u64 Mov(u32 reg, f32 value) {
        return 0x010000000007f000 | u64{std::bit_cast<u32>(value)} << 20 | reg;
    }
    static constexpr u64 Position(u32 component, u32 reg) {
        return 0xeff07f800007ff00 | u64{0x70 + 4 * component} << 20 | reg;
    }

    GraphicsFixture() {
        if constexpr (requires { m.trace.pool_spacing; }) {
            m.trace.pool_spacing = 0x10000;
        }
        CreateTargets(m);
        m.Call("nvnMemoryPoolBuilderSetDefaults", {kBuilder});
        m.Call("nvnMemoryPoolBuilderSetDevice", {kBuilder, kDevice});
        m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, kReadStorage, 0x10000});
        m.Call("nvnMemoryPoolBuilderSetFlags", {kBuilder, 0x62});
        REQUIRE(m.Call("nvnMemoryPoolInitialize", {kShaders, kBuilder}) == 1);
        const auto gpu = m.Call("nvnMemoryPoolGetBufferAddress", {kShaders});
        REQUIRE(m.Call("nvnProgramInitialize", {kProgram, kDevice}) == 1);
        for (u32 i : {0u, 1u}) {
            const u64 control = kControl + 0x1000 * i;
            REQUIRE(m.arena->Write(kPairs + 16 * i, std::array{gpu + 512 * i, control}));
            REQUIRE(m.arena->Write(control, std::array<u32, 5>{0x98761234, 1, 8, 0x120, 0xb}));
            REQUIRE(m.arena->Write(control + 0x700, std::array<u32, 7>{512, 512, 48, 0, 0, i, 0}));
            std::array<u32, 20> header{i ? 0x1462u : 0x461u};
            header[18] = i ? 15 : 0;
            REQUIRE(m.arena->Write(kReadStorage + 512 * i + 48, header));
        }
        constexpr std::array<u64, 18> vertex{kSchedule,          0xefd87f802fc7ff00, 0x3848000001f70001,
                                             0x0400000000270002, kSchedule,          0x3848000001e70202,
                                             0x044bf80000070101, 0x044bf80000070202, kSchedule,
                                             Mov(3, -1),         Mov(4, 1),          Position(0, 1),
                                             kSchedule,          Position(1, 2),     Position(2, 3),
                                             Position(3, 4),     kSchedule,          kExit};
        REQUIRE(m.arena->Write(kReadStorage + 128, vertex));
        SetColor(1, 0);
    }

    void SetColor(f32 red, f32 green) {
        const std::array fragment{kSchedule, Mov(0, red), Mov(1, green), Mov(2, 0),
                                  kSchedule, Mov(3, 1),   kExit};
        REQUIRE(m.arena->Write(kReadStorage + 512 + 128, fragment));
        REQUIRE(m.Call("nvnProgramSetShaders", {kProgram, 2, kPairs}) == 1);
    }

    static constexpr u64 kTextures = kPool + 0x600, kSamplers = kTextures + 32;

    std::array<u64, 2> RegisterTextures() {
        REQUIRE(m.Call("nvnTexturePoolInitialize", {kTextures, kShaders, 0x2000, 32}) == 1);
        REQUIRE(m.Call("nvnSamplerPoolInitialize", {kSamplers, kShaders, 0x3000, 32}) == 1);
        m.Call("nvnTexturePoolRegisterTexture", {kTextures, 7, kFirst, 0});
        m.Call("nvnTexturePoolRegisterTexture", {kTextures, 8, kSecond, 0});
        m.Call("nvnSamplerBuilderSetDevice", {kBuilder, kDevice});
        m.Call("nvnSamplerBuilderSetDefaults", {kBuilder});
        m.Call("nvnSamplerBuilderSetMinMagFilter", {kBuilder, 0, 0});
        m.Call("nvnSamplerPoolRegisterSamplerBuilder", {kSamplers, 3, kBuilder});
        return {m.Call("nvnDeviceGetTextureHandle", {kDevice, 7, 3}),
                m.Call("nvnDeviceGetTextureHandle", {kDevice, 8, 3})};
    }

    void BindScene() {
        m.Call("nvnCommandBufferSetTexturePool", {kCommand, kTextures});
        m.Call("nvnCommandBufferSetSamplerPool", {kCommand, kSamplers});
        m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 3});
    }

    void Target(u64 texture) {
        REQUIRE(m.arena->Write(kBuilder, texture));
        m.Call("nvnCommandBufferSetRenderTargets", {kCommand, 1, kBuilder});
        m.Call("nvnCommandBufferSetViewport", {kCommand, 0, 0, 8, 6});
    }

    void Submit(u64 handle, u64 queue = kQueue) {
        REQUIRE(m.arena->Write(kBuilder, handle));
        m.Run(m.Lookup("nvnQueueSubmitCommands"), {queue, 1, kBuilder});
    }
};

} // namespace lichii::gpu::nvn::test
