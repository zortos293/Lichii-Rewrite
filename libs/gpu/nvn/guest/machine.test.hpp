// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Amberlith contributors
#pragma once

#include <algorithm>
#include <bit>
#include <fstream>

#include <catch2/catch_test_macros.hpp>

#include "cpu/core/process.hpp"
#include "gpu/nvn/api/bindings.hpp"
#include "gpu/nvn/guest/guest.hpp"
#include "os/kernel/memory/memory.hpp"

namespace lichii::gpu::nvn::test {

using P = os::MemoryPermission;
using T = os::MemoryType;
constexpr u64 kCaller = 0x10000, kCode = 0x20000, kData = 0x30000, kStack = 0x60000;
constexpr u64 kDevice = kData, kBuilder = kData + 0x4000, kName = kData + 0x5000;
constexpr u64 kQueue = kData + 0x8000, kCommand = kData + 0xc000, kSync = kData + 0xd000;

constexpr u64 kGpu = 0x100000000, kUpload = kData + 0x20000;

template <class Backend>
struct GuestMachine final : cpu::Host, Memory::Mapping {
    explicit GuestMachine(WindowSystem* display = nullptr, u32 api55_minor = 8)
        : guest{kCode, api55_minor, {0, {}, this}, trace.Get(), trace, display} {}

    std::unique_ptr<os::memory::Arena> arena = os::memory::Arena::Create(32, {.direct_cpu = true});
    std::optional<os::memory::Pins> pins;
    Backend trace{arena.get()};
    Guest guest;
    Inputs inputs{};
    std::unique_ptr<cpu::RecompiledProcess> process;
    std::unique_ptr<cpu::Thread> thread;
    std::vector<Function> calls;
    std::optional<Error> error;
    std::optional<Wait> wait;
    std::optional<cpu::Exception> fault;
    std::optional<cpu::Registers> callback;
    bool returned{};

    std::span<std::byte> Pin(GuestRange range, bool writable) override {
        auto* data = pins->Access(range.address, range.size, writable ? P::ReadWrite : P::Read);
        return data ? std::as_writable_bytes(std::span{data, range.size}) : std::span<std::byte>{};
    }

    cpu::Next Svc(cpu::Registers& regs, u32 svc) noexcept override {
        const bool returning = regs.pc == guest.CallbackReturn() + sizeof(u32) && svc == Guest::kSvc;
        if (returning) {
            if (!callback || callback->sp != regs.sp || callback->tpidrro != regs.tpidrro) {
                error = Error::InvalidState;
                return cpu::Next::Exit;
            }
            regs = *callback;
            callback.reset();
        }
        const auto fn = guest.Trap(regs.pc, svc);
        if (!fn) {
            returned = svc == 0 && regs.pc == kCaller + 8;
            return cpu::Next::Exit;
        }
        if (!returning) {
            calls.push_back(*fn);
        }
        pins.emplace(*arena);
        Frame<u64> frame{};
        std::copy_n(regs.x.begin(), 8, frame.core.begin());
        for (std::size_t i = 0; i < frame.fp.size(); ++i) {
            frame.fp[i] = std::bit_cast<f32>(static_cast<u32>(regs.v[i].low));
        }
        const auto result = returning ? guest.ResumeRecording(*fn, frame) : guest.Invoke(*fn, frame, inputs);
        pins.reset();
        if (!result) {
            error = result.error();
            return cpu::Next::Exit;
        }
        if (*result) {
            wait = **result;
            return cpu::Next::Exit;
        }
        if (const auto request = guest.TakeCallback()) {
            if (callback) {
                error = Error::InvalidState;
                return cpu::Next::Exit;
            }
            callback = regs;
            regs.x[0] = request->buffer;
            regs.x[1] = static_cast<u64>(request->event);
            regs.x[2] = request->minimum;
            regs.x[3] = request->data;
            regs.x[30] = guest.CallbackReturn();
            regs.pc = request->callback;
            return cpu::Next::Resume;
        }
        regs.x[0] = frame.core[0];
        regs.v[0].low = (regs.v[0].low & 0xffffffff00000000ULL) | std::bit_cast<u32>(frame.fp[0]);
        return cpu::Next::Resume;
    }
    cpu::Next Raise(cpu::Registers&, const cpu::Exception& exception) noexcept override {
        fault = exception;
        return cpu::Next::Exit;
    }
    cpu::Next Poll(cpu::Registers&) noexcept override { return cpu::Next::Resume; }
    u64 Ticks() noexcept override { return 0; }

    void Start(std::optional<cpu::CodeImage> extra = {}) {
        REQUIRE(arena);
        REQUIRE(arena->CpuBase());
        const std::array<u32, 2> caller{0xd63f0200, 0xd4000001};
        const auto code = [&](u64 address, std::span<const u32> words) {
            REQUIRE(arena
                        ->Map(address, 0x10000, T::Code, P::ReadExecute,
                              {reinterpret_cast<const u8*>(words.data()), words.size_bytes()})
                        .Ok());
        };
        code(kCaller, caller);
        code(kCode, Guest::Code());
        REQUIRE(arena->Map(kData, 0x30000, T::Normal, P::ReadWrite).Ok());
        std::vector<cpu::CodeImage> images{{kCaller, 4096, {}}, {kCode, 8192, {}}};
        if (extra) {
            images.push_back(*extra);
        }
        auto result = cpu::RecompiledProcess::Create(
            {cpu::Model::CortexA57, cpu::Isa::A64, {arena->CpuBase(), 32}, images});
        REQUIRE(result);
        process = std::move(*result);
        thread = process->NewThread(*this);
    }

    void Drain() {
        pins.emplace(*arena);
        REQUIRE(guest.Pump());
        while (const auto submission = trace.NextCompletion()) {
            REQUIRE(guest.Complete(*submission));
            REQUIRE(guest.Pump());
        }
        pins.reset();
    }

    u64 Run(u64 address, std::array<u64, 8> args, f32 depth = 0) {
        cpu::Registers regs{};
        regs.pc = kCaller;
        regs.sp = kStack;
        regs.x[16] = address;
        std::ranges::copy(args, regs.x.begin());
        regs.v[0].low = std::bit_cast<u32>(depth);
        return RunRegisters(regs);
    }

    u64 RunRegisters(cpu::Registers& regs) {
        returned = false;
        error.reset();
        thread->Run(regs);
        if (wait) {
            Drain();
            Frame<u64> frame{{regs.x[0]}};
            REQUIRE(guest.Resume(*wait, frame, false));
            regs.x[0] = frame.core[0];
            wait.reset();
            thread->Run(regs);
        }
        if (fault) {
            FAIL("guest exception " << static_cast<int>(fault->kind) << " at " << std::hex << fault->address
                                    << ", pc " << regs.pc);
        }
        REQUIRE((returned || error));
        return regs.x[0];
    }

    u64 Lookup(std::string_view name, u64 get = 0) {
        std::ranges::copy(name, arena->Base() + kName);
        arena->Base()[kName + name.size()] = 0;
        const auto address = get ? Run(get, {0, kName}) : Run(guest.Bootstrap(), {kName});
        REQUIRE_FALSE(error);
        return address;
    }

    u64 Call(std::string_view name, std::array<u64, 8> args, f32 depth = 0) {
        const auto result = Run(Lookup(name), args, depth);
        REQUIRE_FALSE(error);
        return result;
    }

    std::optional<Pinned<ImageView>> Image(u64 address) {
        pins.emplace(*arena);
        const auto result = guest.Image(address);
        pins.reset();
        return result;
    }

    void Initialize(u64 queue = kQueue, u64 command = kCommand) {
        Call("nvnDeviceBuilderSetDefaults", {kBuilder});
        Call("nvnDeviceBuilderSetFlags", {kBuilder, 0});
        REQUIRE(Call("nvnDeviceInitialize", {kDevice, kBuilder}) == 1);
        Call("nvnQueueBuilderSetDevice", {kBuilder, kDevice});
        Call("nvnQueueBuilderSetDefaults", {kBuilder});
        REQUIRE(Call("nvnQueueInitialize", {queue, kBuilder}) == 1);
        REQUIRE(Call("nvnCommandBufferInitialize", {command, kDevice}) == 1);
    }
};

constexpr u64 kStorage = kData + 0x10000, kReadStorage = kStorage + 0x10000, kReadback = kReadStorage + 128;
constexpr u64 kPool = kData + 0xe000, kFirst = kData + 0xf000, kSecond = kFirst + 0x200;

template <class Backend>
void CreateTargets(GuestMachine<Backend>& m) {
    m.Start();
    m.Initialize();
    m.Call("nvnMemoryPoolBuilderSetDefaults", {kBuilder});
    m.Call("nvnMemoryPoolBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, kStorage, 0x10000});
    m.Call("nvnMemoryPoolBuilderSetFlags", {kBuilder, 0x21});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {kPool, kBuilder}) == 1);
    m.Call("nvnTextureBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnTextureBuilderSetDefaults", {kBuilder});
    m.Call("nvnTextureBuilderSetSize2D", {kBuilder, 8, 6});
    m.Call("nvnTextureBuilderSetFormat", {kBuilder, 0x25});
    m.Call("nvnTextureBuilderSetStorage", {kBuilder, kPool, 0});
    REQUIRE(m.Call("nvnTextureInitialize", {kFirst, kBuilder}) == 1);
    m.Call("nvnTextureBuilderSetStorage", {kBuilder, kPool, 4096});
    REQUIRE(m.Call("nvnTextureInitialize", {kSecond, kBuilder}) == 1);
    m.Call("nvnCommandBufferAddCommandMemory", {kCommand, kPool, 0xc000, 4096});
}

template <class Backend>
void RecordColors(GuestMachine<Backend>& m) {
    CreateTargets(m);
    constexpr u64 read_pool = kPool + 0x200;
    m.Call("nvnMemoryPoolBuilderSetDefaults", {kBuilder});
    m.Call("nvnMemoryPoolBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, kReadStorage, 0x10000});
    m.Call("nvnMemoryPoolBuilderSetFlags", {kBuilder, 0x21});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {read_pool, kBuilder}) == 1);
    const auto address = m.Call("nvnMemoryPoolGetBufferAddress", {read_pool});
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    auto* scratch = m.arena->Base() + kBuilder;
    const auto bind = [&](u64 target) {
        std::memcpy(scratch, &target, sizeof(target));
        m.Call("nvnCommandBufferSetRenderTargets", {kCommand, 1, kBuilder});
    };
    const auto clear = [&](std::array<f32, 4> rgba) {
        std::memcpy(scratch, rgba.data(), sizeof(rgba));
        m.Call("nvnCommandBufferClearColor", {kCommand, 0, kBuilder, 15});
    };
    bind(kFirst);
    m.Call("nvnCommandBufferSetViewport", {kCommand, 0, 0, 8, 6});
    m.Call("nvnCommandBufferSetScissor", {kCommand, 0, 0, 8, 6});
    clear({1, 0, 0, 1});
    m.Call("nvnCommandBufferSetScissor", {kCommand, 2, 2, 3, 2});
    clear({0, 1, 0, 1});
    bind(kSecond);
    m.Call("nvnCommandBufferSetViewport", {kCommand, 1, 1, 5, 4});
    m.Call("nvnCommandBufferSetScissor", {kCommand, 0, 0, 8, 6});
    clear({0, 0, 1, 1});
    m.Call("nvnCommandBufferBarrier", {kCommand, 0x12});
    const auto copy = [&](u64 texture, std::array<i32, 6> region, u64 offset) {
        std::memcpy(scratch, region.data(), sizeof(region));
        m.Call("nvnCommandBufferCopyTextureToBuffer",
               {kCommand, texture, 0, kBuilder, address + 128 + offset});
    };
    copy(kFirst, {1, 1, 0, 6, 4, 1}, 0);
    copy(kSecond, {2, 0, 0, 3, 2, 1}, 128);
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    CHECK(m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand}) == 696);
    m.Call("nvnTextureFinalize", {kFirst});
    m.Call("nvnTextureFinalize", {kSecond});
    std::memcpy(scratch, &list, sizeof(list));
    m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
    m.Call("nvnDeviceFinalizeCommandHandle", {kDevice, list});
    m.Call("nvnMemoryPoolFinalize", {kPool});
    m.Call("nvnMemoryPoolFinalize", {read_pool});
}

template <class Backend>
void BringUp(GuestMachine<Backend>& m) {
    constexpr u64 image = 0x400000, heap = 0x100000;
    constexpr u64 table_page = image + 0x186b000, table = table_page + 0x988;
    constexpr u64 device = image + 0x186ca08, target = image + 0x1871da8;
    constexpr u64 bootstrap = 0x1841c0, load = 0x185410, allocate = 0x1da960;
    constexpr u64 bring_up = 0xeeff4, after_control = 0xef38c;
    std::ifstream file("amberlith.nro", std::ios::binary);
    std::vector<u8> code(0x3a2000);
    REQUIRE(file.read(reinterpret_cast<char*>(code.data()), static_cast<std::streamsize>(code.size())));
    REQUIRE(m.arena);
    const auto redirect = [&](u64 site, u64 destination) {
        const u32 branch = 0x14000000 | static_cast<u32>(((destination - (image + site)) >> 2) & 0x3ffffff);
        std::memcpy(code.data() + site, &branch, sizeof(branch));
    };
    redirect(bootstrap, m.guest.Bootstrap());
    redirect(0x44860, kCaller + 4);
    redirect(after_control, kCaller + 4);
    constexpr std::array<u32, 3> bump_allocator{0xaa1a03e0, 0x8b01035a, 0xd65f03c0};
    std::memcpy(code.data() + allocate, bump_allocator.data(), sizeof(bump_allocator));
    REQUIRE(m.arena->Map(image, 0x400000, T::Code, P::ReadExecute, code).Ok());
    REQUIRE(m.arena->Map(image + 0x1860000, 0x20000, T::Normal, P::ReadWrite).Ok());
    REQUIRE(m.arena->Map(image + 0x2870000, 0x10000, T::Normal, P::ReadWrite).Ok());
    REQUIRE(m.arena->Map(heap, 0x40000, T::Normal, P::ReadWrite).Ok());
    m.Start(cpu::CodeImage{image, 0x1fd000, {}});
    REQUIRE(m.Run(image + load, {table, kName, 64}) == 1);
    REQUIRE_FALSE(m.error);
    m.Call("nvnDeviceBuilderSetDefaults", {kBuilder});
    REQUIRE(m.Call("nvnDeviceInitialize", {device, kBuilder}) == 1);
    m.calls.clear();
    cpu::Registers regs{};
    regs.pc = image + bring_up;
    regs.sp = kStack - 0x1000;
    regs.x[26] = heap;
    regs.x[27] = table_page;
    m.RunRegisters(regs);
    REQUIRE_FALSE(m.error);
    CHECK(regs.x[26] == heap + 0x1a000);
    CHECK(std::ranges::count(m.calls, Function::MemoryPoolInitialize) == 3);
    REQUIRE_FALSE(m.calls.empty());
    CHECK(m.calls.back() == Function::CommandBufferAddControlMemory);
    const auto view = m.Image(target);
    REQUIRE(view);
    const auto expected = m.trace.Resolve(PoolId{3}, 0, 16384);
    REQUIRE(expected);
    CHECK(view->value == ImageView{*expected, Format::Rgba8Unorm, {64, 64}, BlockLinear{3, 0}});
    CHECK(m.Call("nvnTextureGetTextureAddress", {target}) == kGpu + 0x20000);
}

template <class Backend>
u64 ClearAndRead(GuestMachine<Backend>& m, u64 rgba) {
    constexpr u64 image = 0x400000, clear_and_read = 0xe43e0;
    m.calls.clear();
    const auto pixels = m.Run(image + clear_and_read, {image + rgba, kName, 256});
    REQUIRE_FALSE(m.error);
    CHECK(m.calls == std::vector{Function::MemoryPoolMap, Function::CommandBufferBeginRecording,
                                 Function::CommandBufferSetRenderTargets, Function::CommandBufferSetViewport,
                                 Function::CommandBufferSetScissor, Function::CommandBufferClearColor,
                                 Function::CommandBufferBarrier, Function::MemoryPoolGetBufferAddress,
                                 Function::CommandBufferCopyTextureToBuffer,
                                 Function::CommandBufferEndRecording, Function::QueueSubmitCommands,
                                 Function::QueueFinish});
    REQUIRE(pixels);
    return pixels;
}

} // namespace lichii::gpu::nvn::test
