// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Amberlith contributors
#include "gpu/nvn/guest/graphics.test.hpp"

#include <xcb/xcb.h>

#include "gpu/memory/arena.test.hpp"
#include "gpu/vk/renderer/renderer.hpp"

namespace lichii::gpu::nvn::test {

struct Vulkan final : Mappings {
    struct Lease {
        os::memory::Pins pins;
        vk::VulkanRenderer& renderer;
        GuestRange storage;

        Lease(os::memory::Arena& arena, vk::VulkanRenderer& gpu, GuestRange range)
            : pins{arena}, renderer{gpu}, storage{range} {}
        ~Lease() { renderer.Unmap(storage); }
    };

    std::unique_ptr<xcb_connection_t, decltype(&xcb_disconnect)> display{xcb_connect(nullptr, nullptr),
                                                                         xcb_disconnect};
    os::memory::Arena* arena;
    std::unique_ptr<vk::VulkanRenderer> renderer;
    std::shared_ptr<Lease> mapping;
    u32 completions{};

    explicit Vulkan(os::memory::Arena* memory) : arena{memory} {
        REQUIRE(arena);
        REQUIRE_FALSE(xcb_connection_has_error(display.get()));
        const auto root = xcb_setup_roots_iterator(xcb_get_setup(display.get())).data->root;
        const auto window = xcb_generate_id(display.get());
        REQUIRE_FALSE(xcb_request_check(
            display.get(),
            xcb_create_window_checked(display.get(), XCB_COPY_FROM_PARENT, window, root, 0, 0, 64, 64, 0,
                                      XCB_WINDOW_CLASS_INPUT_OUTPUT, XCB_COPY_FROM_PARENT, 0, nullptr)));
        auto device = vk::Device::Open(host::XcbSurface{display.get(), window});
        REQUIRE(device);
        REQUIRE((*device)->Caps().driver.driverID == VK_DRIVER_ID_MESA_LLVMPIPE);
        auto result = vk::VulkanRenderer::Create(
            std::move(*device), memory::Tracker::Create({arena->CpuBase(), 32}, arena->HostPage()),
            [&](GuestRange range) { return gpu::test::Writable(mapping->pins, range); });
        REQUIRE(result);
        renderer = std::move(*result);
    }

    Renderer& Get() { return *renderer; }
    std::optional<Pinned<u64>> MapPool(const Pool& pool) override {
        if (!pool.description.storage.address) {
            return Pinned<u64>{kGpu + 0x100000, {}};
        }
        mapping = std::make_shared<Lease>(*arena, *renderer, pool.description.storage);
        renderer->Map(pool.id, pool.description.storage);
        if (renderer->Failure()) {
            return {};
        }
        return Pinned<u64>{kGpu + (static_cast<u64>(pool.id) - 1) * 0x10000, std::move(mapping)};
    }
    std::optional<Pinned<UploadSpace>> ReserveUpload(u64 size) override {
        const GuestRange range{kData + 0x6000, arena->HostPage()};
        if (size > range.size) {
            return {};
        }
        mapping = std::make_shared<Lease>(*arena, *renderer, range);
        renderer->Map(PoolId{99}, range);
        if (!renderer->WillWrite(range)) {
            return {};
        }
        auto bytes = gpu::test::Writable(mapping->pins, {range.address, size});
        return Pinned<UploadSpace>{{PoolId{99}, 0, bytes}, std::move(mapping)};
    }
    std::optional<BufferRange> Resolve(PoolId id, u64 offset, u64 size) override {
        return renderer->Resolve(id, offset, size);
    }
    std::optional<Submission> NextCompletion() {
        const auto result = renderer->NextCompletion();
        if (!result) {
            FAIL(result.error().operation << ": " << result.error().result);
        }
        if (*result) {
            ++completions;
        }
        return *result;
    }
};

TEST_CASE("Amberlith judges recorded event writes, adds and a gated cyan readback", "[.amberlith]") {
    GuestMachine<Vulkan> m;
    BringUp(m);
    constexpr u64 image = 0x400000;
    REQUIRE(m.arena->Map(image + 0x1850000, 0x10000, T::Normal, P::ReadWrite).Ok());
    for (u64 add : {0u, 1u}) {
        CAPTURE(add);
        cpu::Registers regs{};
        regs.pc = image + 0xe49e4;
        regs.sp = kStack - 0x1000;
        regs.x[22] = image + 0x20b000;
        regs.x[25] = add;
        m.calls.clear();
        m.RunRegisters(regs);
        REQUIRE_FALSE(m.error);
        REQUIRE(regs.x[30] == image + 0xe4b08);
        REQUIRE(regs.x[2] == 1);
        REQUIRE(regs.x[3] == 1);
        REQUIRE(regs.x[4] == 0);
        REQUIRE(std::ranges::count(m.calls, Function::CommandBufferSignalEvent) == 1);
        REQUIRE(m.trace.completions == add + 1);
    }
    cpu::Registers regs{};
    regs.pc = image + 0xe6fb0;
    regs.sp = kStack - 0x1000;
    regs.x[21] = image + 0x20b000;
    m.calls.clear();
    m.thread->Run(regs);
    REQUIRE_FALSE(m.error);
    REQUIRE(m.wait);
    REQUIRE(m.wait->timeout_ns == 50'000'000);
    m.Drain();
    REQUIRE(m.trace.completions == 2);
    Frame<u64> frame{{regs.x[0]}};
    REQUIRE_FALSE(m.guest.Resume(*m.wait, frame, false));
    REQUIRE(m.guest.Resume(*m.wait, frame, true));
    REQUIRE(frame.core[0] == 2);
    m.wait.reset();
    regs.x[0] = frame.core[0];
    m.RunRegisters(regs);
    REQUIRE_FALSE(m.error);
    REQUIRE(regs.x[30] == image + 0xe7320);
    REQUIRE(regs.x[2] == 1);
    REQUIRE(regs.x[3] == 1);
    REQUIRE(regs.x[4] == 0);
    CHECK(regs.x[19] == 0);
    CHECK(std::ranges::count(m.calls, Function::SyncWait) == 2);
    CHECK(std::ranges::count(m.calls, Function::CommandBufferWaitEvent) == 1);
    CHECK(m.trace.completions == 3);
}

TEST_CASE("Amberlith CopyCase judges all six readback pools including padding", "[.amberlith]") {
    GuestMachine<Vulkan> m;
    BringUp(m);
    constexpr u64 image = 0x400000;
    constexpr u64 bring_levels = 0xef95c, levels_case = 0xea508;
    const auto judge = [&](u64 offset, u32 kind, u64 heap = 0x11a000) {
        cpu::Registers regs{};
        regs.pc = image + offset;
        regs.sp = kStack - 0x1000;
        regs.x[19] = image + 0x20b000;
        regs.x[22] = kind;
        regs.x[23] = offset == levels_case ? regs.x[19] : regs.sp + 0x2c0;
        regs.x[26] = heap;
        regs.x[27] = image + 0x186b000;
        regs.x[28] = regs.sp + 0x670;
        m.calls.clear();
        m.RunRegisters(regs);
        REQUIRE_FALSE(m.error);
        REQUIRE(regs.x[3] == 1);
        REQUIRE(regs.x[4] == 0);
        return regs;
    };
    const auto setup = judge(0xefbec, 0);
    REQUIRE(setup.x[30] == image + 0xefdd0);
    REQUIRE(std::ranges::count(m.calls, Function::TextureInitialize) == 2);
    for (u32 kind = 0; kind < 6; ++kind) {
        CAPTURE(kind);
        const auto result = judge(0xe8c04, kind);
        REQUIRE(result.x[2] == 1);
        REQUIRE(result.x[5] == 0);
        REQUIRE(m.calls.back() == Function::QueueFinish);
        REQUIRE(m.trace.completions == kind + 1);
    }
    const auto levels = judge(bring_levels, 0, setup.x[26]);
    REQUIRE(levels.x[30] == image + 0xf01d8);
    REQUIRE(levels.x[2] == 1);
    REQUIRE(std::ranges::count(m.calls, Function::TextureInitialize) == 1);
    const auto result = judge(levels_case, 0);
    REQUIRE(result.x[2] == 1);
    REQUIRE(std::ranges::count(m.calls, Function::TextureViewSetLevels) == 3);
    REQUIRE(std::ranges::count(m.calls, Function::CommandBufferCopyBufferToTexture) == 3);
    REQUIRE(std::ranges::count(m.calls, Function::CommandBufferCopyTextureToBuffer) == 3);
    REQUIRE(m.calls.back() == Function::QueueFinish);
    REQUIRE(m.trace.completions == 7);
}

TEST_CASE("Amberlith judges a cached pool and copies between two buffer slices", "[.amberlith]") {
    GuestMachine<Vulkan> m;
    BringUp(m);
    constexpr u64 image = 0x400000;
    const auto judge = [&](u64 start, u64 report, std::size_t count) {
        CAPTURE(start);
        cpu::Registers regs{};
        regs.pc = image + start;
        regs.sp = kStack - 0x1000;
        regs.x[19] = regs.x[23] = regs.x[24] = image + 0x20b000;
        regs.x[26] = 0x11a000;
        m.calls.clear();
        m.RunRegisters(regs);
        REQUIRE_FALSE(m.calls.empty());
        CAPTURE(regs.x[30], m.calls.size(), m.calls.back());
        REQUIRE_FALSE(m.error);
        REQUIRE(regs.x[30] == image + report + 4);
        REQUIRE(regs.x[2] == 1);
        REQUIRE(regs.x[3] == 1);
        REQUIRE(regs.x[4] == 0);
        REQUIRE(m.calls.size() == count);
    };
    judge(0xe94a8, 0xe9694, 12);
    CHECK(m.calls.back() == Function::MemoryPoolMap);
    judge(0xea228, 0xea434, 9);
    CHECK(m.calls.back() == Function::MemoryPoolInvalidateMappedRange);
    CHECK(m.trace.completions == 1);
    judge(0xe2788, 0xe28f0, 10);
    CHECK(std::ranges::count(m.calls, Function::MemoryPoolBuilderSetNativeHandleNVX) == 1);
    judge(0xe98a8, 0xe9ab8, 16);
    CHECK(m.calls.back() == Function::BufferFinalize);
    judge(0xeb9b8, 0xebd78, 23);
    CHECK(std::ranges::count(m.calls, Function::BufferFlushMappedRange) == 1);
    CHECK(std::ranges::count(m.calls, Function::BufferInvalidateMappedRange) == 1);
    CHECK(std::ranges::count(m.calls, Function::BufferFinalize) == 2);
    CHECK(m.trace.completions == 2);
}

TEST_CASE("A64 render conditions gate typed image clears but not the fill that changes the condition") {
    GuestMachine<Vulkan> m;
    CreateTargets(m);
    constexpr u64 target = kSecond + 0x200, texture = target + 0x200;
    m.Call("nvnTextureBuilderSetFormat", {kBuilder, 0x28});
    m.Call("nvnTextureBuilderSetStorage", {kBuilder, kPool, 0x2000});
    REQUIRE(m.Call("nvnTextureInitialize", {target, kBuilder}) == 1);
    m.Call("nvnTextureBuilderSetFormat", {kBuilder, 0x27});
    m.Call("nvnTextureBuilderSetStorage", {kBuilder, kPool, 0x3000});
    REQUIRE(m.Call("nvnTextureInitialize", {texture, kBuilder}) == 1);
    constexpr u64 pair = kGpu + 0x6000, region = kBuilder + 32;
    REQUIRE(m.arena->Write(kStorage + 0x6000, std::array<u64, 3>{0, 99, 7}));
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    REQUIRE(m.arena->Write(kBuilder, target));
    m.Call("nvnCommandBufferSetRenderTargets", {kCommand, 1, kBuilder});
    m.Call("nvnCommandBufferSetScissor", {kCommand, 1, 2, 4, 2});
    REQUIRE(m.arena->Write(region, std::array<i32, 6>{3, 0, 0, 2, 5, 1}));
    const auto clears = [&](u64 mask) {
        m.Call("nvnCommandBufferSetRenderEnableConditional", {kCommand, 0, pair});
        REQUIRE(m.arena->Write(kBuilder, std::array<i32, 4>{-1, 2, -3, 4}));
        m.Call("nvnCommandBufferClearColori", {kCommand, 0, kBuilder, mask});
        REQUIRE(m.arena->Write(kBuilder, std::array<u32, 4>{11, 22, 33, 44}));
        m.Call("nvnCommandBufferClearTextureui", {kCommand, texture, 0, region, kBuilder, mask});
    };
    clears(15);
    m.Call("nvnCommandBufferClearBuffer", {kCommand, pair, 4, 7});
    clears(5);
    REQUIRE(m.arena->Write(region, std::array<i32, 6>{0, 0, 0, 8, 6, 1}));
    m.Call("nvnCommandBufferCopyTextureToBuffer", {kCommand, target, 0, region, kGpu + 0x8000});
    m.Call("nvnCommandBufferCopyTextureToBuffer", {kCommand, texture, 0, region, kGpu + 0x9000});
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    REQUIRE(m.arena->Write(kBuilder, list));
    m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
    m.Call("nvnQueueFinish", {kQueue});
    REQUIRE(m.arena->Read<u64>(kStorage + 0x6000) == 7);
    for (u32 i = 0; i < 48; ++i) {
        const auto x = i % 8, y = i / 8;
        const bool scissored = x >= 1 && x < 5 && y >= 2 && y < 4;
        const bool selected = x >= 3 && x < 5 && y < 5;
        CHECK(m.arena->Read<u32>(kStorage + 0x8000 + i * 4) == (scissored ? 0x00fd00ffu : 0u));
        CHECK(m.arena->Read<u32>(kStorage + 0x9000 + i * 4) == (selected ? 0x0021000bu : 0u));
    }
}

TEST_CASE("A64 word clear reaches only its range and precedes the next copy") {
    GuestMachine<Vulkan> m;
    CreateTargets(m);
    constexpr u64 page = 0x8000;
    std::memset(m.arena->Base() + kStorage + page, 0xa5, 4096);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferClearBuffer", {kCommand, kGpu + page + 16, 96, 0xc0ffee11});
    CHECK(m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand}) == 32);
    m.Call("nvnCommandBufferCopyBufferToBuffer", {kCommand, kGpu + page, kGpu + page + 4096, 4096});
    const auto handle = m.Call("nvnCommandBufferEndRecording", {kCommand});
    CHECK(m.arena->Read<u32>(kStorage + page + 16) == 0xa5a5a5a5);
    REQUIRE(m.arena->Write(kBuilder, handle));
    m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
    m.Call("nvnQueueFinish", {kQueue});
    REQUIRE(m.trace.completions == 1);
    for (u64 i = 0; i < 4096; i += 4) {
        const u32 expected = i >= 16 && i < 112 ? 0xc0ffee11 : 0xa5a5a5a5;
        REQUIRE(m.arena->Read<u32>(kStorage + page + i) == expected);
        REQUIRE(m.arena->Read<u32>(kStorage + page + 4096 + i) == expected);
    }
}

TEST_CASE("Submitted A64 buffer slices keep pool storage until Vulkan writeback") {
    GuestMachine<Vulkan> m;
    m.Start();
    m.Initialize();
    m.Call("nvnMemoryPoolBuilderSetDefaults", {kBuilder});
    m.Call("nvnMemoryPoolBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, kStorage, 0x10000});
    m.Call("nvnMemoryPoolBuilderSetFlags", {kBuilder, 0x24});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {kPool, kBuilder}) == 1);
    m.Call("nvnCommandBufferAddCommandMemory", {kCommand, kPool, 0xc000, 4096});
    m.Call("nvnBufferBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnBufferBuilderSetDefaults", {kBuilder});
    m.Call("nvnBufferBuilderSetStorage", {kBuilder, kPool, 0x400, 0x800});
    REQUIRE(m.Call("nvnBufferInitialize", {kFirst, kBuilder}) == 1);
    m.Call("nvnBufferBuilderSetStorage", {kBuilder, kPool, 0x1400, 0x800});
    REQUIRE(m.Call("nvnBufferInitialize", {kSecond, kBuilder}) == 1);
    const auto source = m.Call("nvnBufferGetAddress", {kFirst});
    const auto destination = m.Call("nvnBufferGetAddress", {kSecond});
    const auto mapped = m.Call("nvnBufferMap", {kFirst});
    REQUIRE(mapped == kStorage + 0x400);
    std::memset(m.arena->Base() + kStorage, 0xa5, 0x2000);
    std::memset(m.arena->Base() + mapped, 0x5c, 0x800);
    m.Call("nvnBufferFlushMappedRange", {kFirst, 0, 0x800});
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferCopyBufferToBuffer", {kCommand, source, destination, 0x800});
    const auto handle = m.Call("nvnCommandBufferEndRecording", {kCommand});
    std::memcpy(m.arena->Base() + kBuilder, &handle, sizeof(handle));
    m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
    m.Call("nvnDeviceFinalizeCommandHandle", {kDevice, handle});
    m.Call("nvnBufferFinalize", {kFirst});
    m.Call("nvnBufferFinalize", {kSecond});
    m.Call("nvnMemoryPoolFinalize", {kPool});
    CHECK_FALSE(m.arena->Unmap(kStorage, 0x10000).Ok());
    m.Drain();
    REQUIRE(m.trace.completions == 1);
    for (u64 i = 0; i < 0x2000; ++i) {
        const auto offset = i % 0x1000;
        REQUIRE(m.arena->Base()[kStorage + i] == (offset >= 0x400 && offset < 0xc00 ? 0x5c : 0xa5));
    }
    CHECK(m.arena->Unmap(kStorage, 0x10000).Ok());
}

TEST_CASE("Reusable image copies retire with their pool, not with a different command pool") {
    GuestMachine<Vulkan> m;
    CreateTargets(m);
    constexpr u64 commands = kPool + 0x200;
    m.Call("nvnMemoryPoolBuilderSetDefaults", {kBuilder});
    m.Call("nvnMemoryPoolBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, kReadStorage, 0x10000});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {commands, kBuilder}) == 1);
    m.Call("nvnCommandBufferAddCommandMemory", {kCommand, commands, 0xc000, 4096});
    const auto gpu = m.Call("nvnMemoryPoolGetBufferAddress", {commands});
    auto* bytes = m.arena->Base();
    constexpr std::array<i32, 6> region{0, 0, 0, 8, 6, 1};
    std::memcpy(bytes + kBuilder, region.data(), sizeof(region));
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferCopyBufferToTexture", {kCommand, gpu, kFirst, 0, kBuilder});
    m.Call("nvnCommandBufferCopyTextureToTexture", {kCommand, kFirst, 0, kBuilder, kSecond, 0, kBuilder});
    m.Call("nvnCommandBufferCopyTextureToBuffer", {kCommand, kSecond, 0, kBuilder, gpu + 4096});
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    std::memcpy(bytes + kBuilder, &list, sizeof(list));
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferCopyCommands", {kCommand, 1, kBuilder});
    const auto copy = m.Call("nvnCommandBufferEndRecording", {kCommand});
    m.Call("nvnTextureFinalize", {kFirst});
    m.Call("nvnTextureFinalize", {kSecond});
    constexpr u64 length = 8 * 6 * 4;
    auto* source = bytes + kReadStorage;
    const auto submit = [&](int value) {
        REQUIRE(m.trace.renderer->WillWrite({kReadStorage, length}));
        std::memset(source, value, length);
        m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
    };
    submit(0x42);
    m.Drain();
    REQUIRE(std::memcmp(source, source + 4096, length) == 0);
    submit(0x81);
    SECTION("Close after completion") {
        m.Drain();
        m.Call("nvnMemoryPoolFinalize", {kPool});
    }
    SECTION("Close before issue") {
        m.Call("nvnMemoryPoolFinalize", {kPool});
        CHECK_FALSE(m.arena->Unmap(kStorage, 0x10000).Ok());
        m.Drain();
    }
    REQUIRE(m.trace.completions == 2);
    REQUIRE(std::memcmp(source, source + 4096, length) == 0);
    REQUIRE(m.arena->Unmap(kStorage, 0x10000).Ok());
    REQUIRE(m.arena->Map(kStorage, 0x10000, T::Normal, P::ReadWrite).Ok());
    m.Call("nvnMemoryPoolBuilderSetDefaults", {kBuilder});
    m.Call("nvnMemoryPoolBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, kStorage, 0x10000});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {kPool, kBuilder}) == 1);
    for (auto stale : {list, copy}) {
        std::memcpy(bytes + kBuilder, &stale, sizeof(stale));
        m.Run(m.Lookup("nvnQueueSubmitCommands"), {kQueue, 1, kBuilder});
        CHECK(m.error == Error::InvalidHandle);
    }
}

TEST_CASE("Vulkan copies follow virtual remaps at submit and retain the submitted physical page") {
    GuestMachine<Vulkan> m;
    m.Start();
    m.Initialize();
    constexpr u64 page = 0x10000, storage = 0x100000, virt = kSecond, physical = kFirst;
    REQUIRE(m.arena->Map(storage, 2 * page, T::Normal, P::ReadWrite).Ok());
    m.Call("nvnMemoryPoolBuilderSetDefaults", {kBuilder});
    m.Call("nvnMemoryPoolBuilderSetDevice", {kBuilder, kDevice});
    const auto pool = [&](u64 object, u64 data, u64 size, u64 flags) {
        m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, data, size});
        m.Call("nvnMemoryPoolBuilderSetFlags", {kBuilder, flags});
        REQUIRE(m.Call("nvnMemoryPoolInitialize", {object, kBuilder}) == 1);
    };
    pool(kPool, kStorage, page, 0x22);
    pool(physical, storage, 2 * page, 0x10a);
    pool(virt, 0, 2 * page, 0x221);
    const auto gpu = m.Call("nvnMemoryPoolGetBufferAddress", {virt});
    const auto map = [&](u64 offset) {
        const std::array<u64, 5> mapping{physical, offset, 0, page, 0};
        std::memcpy(m.arena->Base() + kBuilder, mapping.data(), sizeof(mapping));
        REQUIRE(m.Call("nvnMemoryPoolMapVirtual", {virt, 1, kBuilder}) == 1);
    };
    const auto copy = [&](u64 src, u64 dst) {
        m.Call("nvnCommandBufferBeginRecording", {kCommand});
        m.Call("nvnCommandBufferCopyBufferToBuffer", {kCommand, src, dst, 1024});
        return m.Call("nvnCommandBufferEndRecording", {kCommand});
    };
    const auto submit = [&](u64 list) {
        std::memcpy(m.arena->Base() + kBuilder, &list, sizeof(list));
        m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
    };
    auto* data = m.arena->Base() + storage;
    auto* read = m.arena->Base() + kStorage;
    std::memset(data, 0x5a, 2 * page);
    for (u32 i = 0; i < 1024; ++i) {
        data[page + 256 + i] = static_cast<u8>(i * 17);
    }
    map(page);
    const auto list = copy(gpu + 256, kGpu);
    submit(list);
    map(0);
    m.Drain();
    REQUIRE(std::memcmp(data + page + 256, read, 1024) == 0);
    submit(list);
    m.Drain();
    REQUIRE(std::memcmp(data + 256, read, 1024) == 0);
    REQUIRE(m.trace.renderer->WillWrite({kStorage, 1024}));
    std::memset(read, 0x37, 1024);
    submit(copy(kGpu, gpu + 256));
    m.Call("nvnMemoryPoolFinalize", {virt});
    m.Call("nvnMemoryPoolFinalize", {physical});
    CHECK_FALSE(m.arena->Unmap(storage, 2 * page).Ok());
    m.Drain();
    REQUIRE(m.trace.completions == 3);
    CHECK(data[255] == 0x5a);
    CHECK(data[1280] == 0x5a);
    REQUIRE(std::memcmp(data + 256, read, 1024) == 0);
    CHECK(m.arena->Unmap(storage, 2 * page).Ok());
}

TEST_CASE("An in-list fence exposes the first Vulkan copy before the second copy issues") {
    GuestMachine<Vulkan> m;
    CreateTargets(m);
    constexpr auto tail = kSync + 0x100;
    for (auto sync : {kSync, tail}) {
        REQUIRE(m.Call("nvnSyncInitialize", {sync, kDevice}) == 1);
    }
    auto* bytes = m.arena->Base() + kStorage;
    std::memset(bytes, 0x5c, 256);
    std::memset(bytes + 256, 0xaa, 256);
    std::memset(bytes + 512, 0, 256);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferCopyBufferToBuffer", {kCommand, kGpu, kGpu + 512, 256});
    m.Call("nvnCommandBufferFenceSync", {kCommand, kSync, 0, 0});
    m.Call("nvnCommandBufferCopyBufferToBuffer", {kCommand, kGpu + 256, kGpu + 512, 256});
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    std::memcpy(m.arena->Base() + kBuilder, &list, sizeof(list));
    m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
    m.Call("nvnQueueFenceSync", {kQueue, tail, 0, 0});
    m.Call("nvnDeviceFinalizeCommandHandle", {kDevice, list});
    m.Call("nvnTextureFinalize", {kFirst});
    m.Call("nvnTextureFinalize", {kSecond});
    m.Call("nvnMemoryPoolFinalize", {kPool});
    m.Call("nvnQueueFlush", {kQueue});
    CHECK(m.Call("nvnSyncWait", {kSync, 0}) == 2);
    m.pins.emplace(*m.arena);
    Frame<u64> frame{{kSync, 10000000000}};
    const auto wait = m.guest.Invoke(Function::SyncWait, frame);
    m.pins.reset();
    REQUIRE(wait);
    REQUIRE(*wait);
    CHECK_FALSE(m.guest.Resume(**wait, frame, false));
    const auto first = m.trace.NextCompletion();
    REQUIRE(first);
    CHECK_FALSE(m.guest.Resume(**wait, frame, false));
    REQUIRE(m.guest.Complete(*first));
    REQUIRE(m.guest.Resume(**wait, frame, false));
    CHECK(frame.core[0] == 1);
    CHECK(m.Call("nvnSyncWait", {kSync, 0}) == 0);
    CHECK(m.Call("nvnSyncWait", {tail, 0}) == 2);
    CHECK_FALSE(m.trace.NextCompletion());
    CHECK_FALSE(m.arena->Unmap(kStorage, 0x10000).Ok());
    CHECK(std::memcmp(bytes, bytes + 512, 256) == 0);
    m.Run(m.Lookup("nvnQueueFinalize"), {kQueue});
    CHECK(m.error == Error::InvalidState);
    CHECK(m.Call("nvnSyncWait", {tail, ~u64{0}}) == 1);
    CHECK(m.trace.completions == 2);
    CHECK(std::memcmp(bytes + 256, bytes + 512, 256) == 0);
    CHECK(m.arena->Unmap(kStorage, 0x10000).Ok());
    m.Call("nvnQueueFinalize", {kQueue});
}

TEST_CASE("A64 paired clears retain both block-linear targets after the depth pool retires") {
    GuestMachine<Vulkan> m;
    CreateTargets(m);
    m.Call("nvnTextureFinalize", {kFirst});
    m.Call("nvnTextureFinalize", {kSecond});
    m.Call("nvnTextureBuilderSetSize2D", {kBuilder, 64, 64});
    m.Call("nvnTextureBuilderSetStorage", {kBuilder, kPool, 0});
    REQUIRE(m.Call("nvnTextureInitialize", {kFirst, kBuilder}) == 1);
    constexpr u64 depth_pool = kPool + 0x200, builder = kBuilder + 0x200;
    m.Call("nvnMemoryPoolBuilderSetDefaults", {builder});
    m.Call("nvnMemoryPoolBuilderSetDevice", {builder, kDevice});
    m.Call("nvnMemoryPoolBuilderSetStorage", {builder, kReadStorage, 0x10000});
    m.Call("nvnMemoryPoolBuilderSetFlags", {builder, 0x21});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {depth_pool, builder}) == 1);
    m.Call("nvnTextureBuilderSetFormat", {kBuilder, 0x34});
    m.Call("nvnTextureBuilderSetStorage", {kBuilder, depth_pool, 0});
    REQUIRE(m.Call("nvnTextureInitialize", {kSecond, kBuilder}) == 1);
    auto* scratch = m.arena->Base() + kBuilder;
    std::memcpy(scratch, &kFirst, sizeof(kFirst));
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferSetRenderTargets", {kCommand, 1, kBuilder, 0, kSecond});
    CHECK(m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand}) == 328);
    constexpr std::array<f32, 4> blue{0, 0, 1, 1};
    std::memcpy(scratch, blue.data(), sizeof(blue));
    m.Call("nvnCommandBufferClearDepthStencil", {kCommand, 1, 0, 0}, 1.f);
    m.Call("nvnCommandBufferClearColor", {kCommand, 0, kBuilder, 15});
    std::memcpy(scratch, &kFirst, sizeof(kFirst));
    m.Call("nvnCommandBufferSetRenderTargets", {kCommand, 1, kBuilder});
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    std::memcpy(scratch, &list, sizeof(list));
    m.Call("nvnTextureFinalize", {kSecond});
    m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
    m.Call("nvnMemoryPoolFinalize", {depth_pool});
    m.Run(m.Lookup("nvnDeviceFinalizeCommandHandle"), {kDevice, list});
    CHECK(m.error == Error::InvalidHandle);
    CHECK_FALSE(m.arena->Unmap(kReadStorage, 0x10000).Ok());
    m.Drain();
    REQUIRE(m.trace.completions == 1);
    for (u32 i = 0; i < 64 * 64 * 4; i += 4) {
        REQUIRE(m.arena->Read<f32>(kReadStorage + i) == 1.f);
        REQUIRE(m.arena->Read<u32>(kStorage + i) == 0xffff0000u);
    }
    CHECK(m.arena->Read<u32>(kReadStorage + 0x4000) == 0);
    CHECK(m.arena->Unmap(kReadStorage, 0x10000).Ok());
}

TEST_CASE("A64 D24S8 uses a packed depth page and refuses incompatible render views") {
    GuestMachine<Vulkan> m;
    CreateTargets(m);
    m.Call("nvnTextureFinalize", {kSecond});
    constexpr u64 pool = kPool + 0x200, builder = kBuilder + 0x200, view = builder + 0x100;
    m.Call("nvnMemoryPoolBuilderSetDefaults", {builder});
    m.Call("nvnMemoryPoolBuilderSetDevice", {builder, kDevice});
    m.Call("nvnMemoryPoolBuilderSetStorage", {builder, kReadStorage, 0x10000});
    m.Call("nvnMemoryPoolBuilderSetFlags", {builder, 0x21});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {pool, builder}) == 1);
    m.Call("nvnTextureBuilderSetFormat", {kBuilder, 0x35});
    m.Call("nvnTextureBuilderSetStorage", {kBuilder, pool, 0});
    CHECK(m.Call("nvnTextureBuilderGetStorageClass", {kBuilder}) == 0x146);
    CHECK(m.Call("nvnTextureBuilderGetRawStorageClass", {kBuilder}) == 2);
    REQUIRE(m.Call("nvnTextureInitialize", {kSecond, kBuilder}) == 1);
    constexpr u64 many = kSecond + 0x200;
    m.Call("nvnTextureBuilderSetFormat", {kBuilder, 0x25});
    m.Call("nvnTextureBuilderSetStorage", {kBuilder, kPool, 4096});
    m.Call("nvnTextureBuilderSetTarget", {kBuilder, 5});
    m.Call("nvnTextureBuilderSetSamples", {kBuilder, 4});
    REQUIRE(m.Call("nvnTextureInitialize", {many, kBuilder}) == 1);
    REQUIRE(m.arena->Write(kBuilder, many));
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Run(m.Lookup("nvnCommandBufferSetRenderTargets"), {kCommand, 1, kBuilder, 0, kSecond});
    REQUIRE(m.error == Error::Unsupported);
    CHECK(m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand}) == 0);
    REQUIRE(m.arena->Write(kBuilder, kFirst));
    m.Call("nvnTextureViewSetDefaults", {view});
    for (u32 format : {0x25u, 0x34u}) {
        m.Call("nvnTextureViewSetFormat", {view, format});
        m.Run(m.Lookup("nvnCommandBufferSetRenderTargets"), {kCommand, 1, kBuilder, 0, kSecond, view});
        REQUIRE(m.error == Error::Unsupported);
    }
    m.Call("nvnCommandBufferSetRenderTargets", {kCommand, 1, kBuilder, 0, kSecond});
    m.Call("nvnCommandBufferClearDepthStencil", {kCommand, 1, 0x5b, 0xff}, 1.f);
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    REQUIRE(m.arena->Write(kBuilder, list));
    m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
    m.Drain();
    REQUIRE(m.trace.completions == 1);
    for (u32 i = 0; i < 0x10000; i += 4) {
        REQUIRE(m.arena->Read<u32>(kReadStorage + i) == (i < 8 * 6 * 4 ? 0xffffff5bu : 0u));
    }
}

TEST_CASE("A64 resolve makes the previous submission's D32F clear visible before completion") {
    GuestMachine<Vulkan> m;
    CreateTargets(m);
    constexpr u64 offset = 0x2000;
    m.Call("nvnTextureFinalize", {kSecond});
    m.Call("nvnTextureBuilderSetFlags", {kBuilder, 0x40});
    m.Call("nvnTextureBuilderSetFormat", {kBuilder, 0x34});
    m.Call("nvnTextureBuilderSetStorage", {kBuilder, kPool, offset});
    REQUIRE(m.Call("nvnTextureInitialize", {kSecond, kBuilder}) == 1);
    const auto submit = [&] {
        const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
        REQUIRE(m.arena->Write(kBuilder, list));
        m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
        m.Call("nvnDeviceFinalizeCommandHandle", {kDevice, list});
    };
    REQUIRE(m.arena->Write(kBuilder, kFirst));
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferSetRenderTargets", {kCommand, 1, kBuilder, 0, kSecond});
    m.Call("nvnCommandBufferClearDepthStencil", {kCommand, 1}, 0.625f);
    submit();
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferResolveDepthBuffer", {kCommand});
    submit();
    m.Call("nvnTextureFinalize", {kSecond});
    CHECK(m.arena->Read<f32>(kStorage + offset) == 0.f);
    REQUIRE((m.guest.Pump() == 2u));
    REQUIRE_FALSE(m.trace.renderer->Failure());
    CHECK(m.trace.completions == 0);
    for (u32 y = 0; y < 6; ++y) {
        for (u32 x = 0; x < 32; ++x) {
            REQUIRE(m.arena->Read<f32>(kStorage + offset + y * 128 + x * 4) == (x < 8 ? 0.625f : 0.f));
        }
    }
    m.Drain();
    CHECK(m.trace.completions == 2);
}

TEST_CASE("An unsupported Vulkan suffix cannot retire a second in-list fence") {
    GuestMachine<Vulkan> m;
    CreateTargets(m);
    constexpr auto tail = kSync + 0x100;
    REQUIRE(m.Call("nvnSyncInitialize", {kSync, kDevice}) == 1);
    REQUIRE(m.Call("nvnSyncInitialize", {tail, kDevice}) == 1);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferClearDepthStencil", {kCommand, 1, 0, 0}, 0.625f);
    m.Call("nvnCommandBufferFenceSync", {kCommand, kSync, 0, 0});
    m.Call("nvnCommandBufferClearDepthStencil", {kCommand, 1, 1, 0xff}, 0.25f);
    m.Call("nvnCommandBufferFenceSync", {kCommand, tail, 0, 0});
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    std::memcpy(m.arena->Base() + kBuilder, &list, sizeof(list));
    {
        const auto buffer = m.guest.Storage().Buffer(kGpu, 256);
        REQUIRE(buffer);
        const ImageView depth{buffer->value, Format::D32Float, {8, 8}, Linear{32}};
        m.inputs.depth = Pinned<ImageView>{depth, buffer->owner};
        m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
        m.inputs = {};
    }
    REQUIRE((m.guest.Pump() == 1u));
    const auto first = m.trace.NextCompletion();
    REQUIRE(first);
    REQUIRE(m.guest.Complete(*first));
    CHECK(m.Call("nvnSyncWait", {kSync, 0}) == 0);
    CHECK(m.Call("nvnSyncWait", {tail, 0}) == 2);
    REQUIRE((m.guest.Pump() == 1u));
    REQUIRE(m.trace.renderer->Failure());
    CHECK_FALSE(m.trace.renderer->NextCompletion());
    CHECK(m.Call("nvnSyncWait", {tail, 0}) == 2);
    for (u64 offset = 0; offset < 256; offset += 4) {
        CHECK(m.arena->Read<f32>(kStorage + offset) == 0.625f);
    }
}

TEST_CASE("A64 subregion copies preserve surrounding texels, pitched rows and guards") {
    GuestMachine<Vulkan> m;
    CreateTargets(m);
    constexpr u64 source = 0x8000, destination = 0x9000;
    constexpr std::array<u32, 8> pattern{1, 2, 3, 0xff, 0xff, 4, 5, 6};
    auto* storage = m.arena->Base() + kStorage;
    std::memcpy(storage + source, pattern.data(), sizeof(pattern));
    std::memset(storage + destination, 0xa5, 512);
    const auto region = [&](u64 address, std::array<i32, 6> rect) {
        std::memcpy(m.arena->Base() + address, rect.data(), sizeof(rect));
    };
    region(kBuilder, {1, 2, 0, 3, 2, 1});
    region(kBuilder + 32, {4, 3, 0, 3, 2, 1});
    region(kBuilder + 64, {0, 0, 0, 8, 6, 1});
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferSetCopyRowStride", {kCommand, 20});
    m.Call("nvnCommandBufferCopyBufferToTexture", {kCommand, kGpu + source, kFirst, 0, kBuilder});
    m.Call("nvnCommandBufferCopyTextureToTexture",
           {kCommand, kFirst, 0, kBuilder, kSecond, 0, kBuilder + 32, 4});
    m.Call("nvnCommandBufferCopyTextureToBuffer",
           {kCommand, kSecond, 0, kBuilder + 32, kGpu + destination + 4, 8});
    m.Call("nvnCommandBufferSetCopyRowStride", {kCommand, 0});
    m.Call("nvnCommandBufferCopyTextureToBuffer",
           {kCommand, kSecond, 0, kBuilder + 64, kGpu + destination + 64});
    const auto handle = m.Call("nvnCommandBufferEndRecording", {kCommand});
    CHECK(m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand}) == 608);
    std::memset(m.arena->Base() + kBuilder, 0, 96);
    std::memcpy(m.arena->Base() + kBuilder, &handle, sizeof(handle));
    m.Call("nvnTextureFinalize", {kFirst});
    m.Call("nvnTextureFinalize", {kSecond});
    m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
    m.Call("nvnDeviceFinalizeCommandHandle", {kDevice, handle});
    m.Call("nvnMemoryPoolFinalize", {kPool});
    CHECK_FALSE(m.arena->Unmap(kStorage, 0x10000).Ok());
    m.Drain();
    REQUIRE(m.trace.completions == 1);
    constexpr u32 guard = 0xa5a5a5a5;
    constexpr std::array<u32, 10> pitched{guard, 6, 5, 4, guard, guard, 3, 2, 1, guard};
    for (u64 i = 0; i < pitched.size(); ++i) {
        CHECK(m.arena->Read<u32>(kStorage + destination + i * 4) == pitched[i]);
    }
    for (u32 y = 0; y < 6; ++y) {
        for (u32 x = 0; x < 8; ++x) {
            const auto pixel = x >= 4 && x < 7 && y >= 3 && y < 5 ? (y - 3) * 3 + 7 - x : 0;
            CHECK(m.arena->Read<u32>(kStorage + destination + 64 + 4 * (y * 8 + x)) == pixel);
        }
    }
    CHECK(m.arena->Unmap(kStorage, 0x10000).Ok());
}

TEST_CASE("A64 views retain exactly one array mip through clear, blit and readback") {
    GuestMachine<Vulkan> m;
    CreateTargets(m);
    m.Call("nvnTextureFinalize", {kFirst});
    m.Call("nvnTextureFinalize", {kSecond});
    m.Call("nvnTextureBuilderSetTarget", {kBuilder, 4});
    m.Call("nvnTextureBuilderSetSize3D", {kBuilder, 64, 64, 2});
    m.Call("nvnTextureBuilderSetLevels", {kBuilder, 3});
    m.Call("nvnTextureBuilderSetStorage", {kBuilder, kPool, 0});
    REQUIRE(m.Call("nvnTextureInitialize", {kFirst, kBuilder}) == 1);
    constexpr u64 source = kBuilder + 16, destination = kBuilder + 32, region = kBuilder + 48;
    constexpr std::array<u64, 2> pointers{kFirst, source};
    constexpr std::array<f32, 4> red{1, 0, 0, 1};
    constexpr std::array<i32, 6> rect{0, 0, 0, 32, 32, 1};
    auto* bytes = m.arena->Base();
    std::memset(bytes + kStorage, 0xa5, 0xc000);
    std::memcpy(bytes + kBuilder, pointers.data(), sizeof(pointers));
    m.Call("nvnTextureViewSetDefaults", {source});
    m.Call("nvnTextureViewSetTarget", {source, 1});
    m.Call("nvnTextureViewSetLevels", {source, 1, 1});
    m.Call("nvnTextureViewSetLayers", {source, 1, 1});
    std::memcpy(bytes + destination, bytes + source, 16);
    m.Call("nvnTextureViewSetLayers", {destination, 0, 1});
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferSetRenderTargets", {kCommand, 1, kBuilder, kBuilder + 8});
    std::memcpy(bytes + kBuilder, red.data(), sizeof(red));
    m.Call("nvnCommandBufferSetViewport", {kCommand, 0, 0, 32, 32});
    m.Call("nvnCommandBufferSetScissor", {kCommand, 0, 0, 32, 32});
    m.Call("nvnCommandBufferClearColor", {kCommand, 0, kBuilder, 15});
    m.Call("nvnCommandBufferBarrier", {kCommand, 0x12});
    std::memcpy(bytes + region, rect.data(), sizeof(rect));
    m.Call("nvnCommandBufferCopyTextureToTexture",
           {kCommand, kFirst, source, region, kFirst, destination, region});
    m.Call("nvnCommandBufferCopyTextureToBuffer", {kCommand, kFirst, destination, region, kGpu + 0xd000});
    const auto handle = m.Call("nvnCommandBufferEndRecording", {kCommand});
    std::memset(bytes + kBuilder, 0xee, 96);
    std::memcpy(bytes + kBuilder, &handle, sizeof(handle));
    m.Call("nvnTextureFinalize", {kFirst});
    m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
    m.Call("nvnDeviceFinalizeCommandHandle", {kDevice, handle});
    m.Call("nvnMemoryPoolFinalize", {kPool});
    CHECK_FALSE(m.arena->Unmap(kStorage, 0x10000).Ok());
    m.Drain();
    REQUIRE(m.trace.completions == 1);
    for (u32 i = 0; i < 0xc000; i += 4) {
        const u32 offset = i % 0x6000;
        const bool selected = offset >= 0x4000 && offset < 0x5000;
        REQUIRE(m.arena->Read<u32>(kStorage + i) == (selected ? 0xff0000ff : 0xa5a5a5a5));
    }
    for (u32 i = 0; i < 0x1000; i += 4) {
        REQUIRE(m.arena->Read<u32>(kStorage + 0xd000 + i) == 0xff0000ff);
    }
    CHECK_FALSE(m.arena->Unmap(kStorage, 0x10000).Ok());
    m.Call("nvnQueueFinalize", {kQueue});
    CHECK(m.arena->Unmap(kStorage, 0x10000).Ok());
}

TEST_CASE("A64 CPU texels reach Vulkan and return with independent row strides") {
    GuestMachine<Vulkan> m;
    CreateTargets(m);
    m.Call("nvnTextureFinalize", {kFirst});
    m.Call("nvnTextureFinalize", {kSecond});
    m.Call("nvnTextureBuilderSetSize2D", {kBuilder, 64, 64});
    m.Call("nvnTextureBuilderSetStorage", {kBuilder, kPool, 0});
    REQUIRE(m.Call("nvnTextureInitialize", {kFirst, kBuilder}) == 1);
    constexpr auto region = kBuilder + 128, src = kReadStorage, back = src + 16384;
    auto* bytes = m.arena->Base();
    for (u32 i = 0; i < 16384; ++i) {
        bytes[src + i] = static_cast<u8>(i * 7 + (i >> 8));
    }
    REQUIRE(m.arena->Write(region, std::array<i32, 6>{0, 0, 0, 64, 64, 1}));
    m.Call("nvnTextureWriteTexels", {kFirst, 0, region, src});
    m.Call("nvnTextureFlushTexels", {kFirst, 0, region});
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferBarrier", {kCommand, 0x12});
    m.Call("nvnCommandBufferCopyTextureToBuffer", {kCommand, kFirst, 0, region, kGpu + 0x8000});
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    REQUIRE(m.arena->Write(kBuilder, list));
    m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
    m.Call("nvnQueueFinish", {kQueue});
    REQUIRE(m.trace.completions == 1);
    m.Call("nvnTextureInvalidateTexels", {kFirst, 0, region});
    m.Call("nvnTextureReadTexels", {kFirst, 0, region, back});
    CHECK(std::memcmp(bytes + src, bytes + back, 16384) == 0);
    CHECK(std::memcmp(bytes + src, bytes + kStorage + 0x8000, 16384) == 0);
    REQUIRE(m.arena->Write(region, std::array<i32, 6>{8, 4, 0, 16, 8, 1}));
    std::memset(bytes + back, 0xa5, 768);
    m.Call("nvnTextureWriteTexelsStrided", {kFirst, 0, region, src, 80, 0});
    m.Call("nvnTextureReadTexelsStrided", {kFirst, 0, region, back, 96, 0});
    for (u32 i = 0; i < 768; ++i) {
        CHECK(bytes[back + i] == (i % 96 < 64 ? bytes[src + i / 96 * 80 + i % 96] : 0xa5));
    }
}

TEST_CASE("A64 Vulkan buffer copies address one array layer or interleaved volume slice") {
    GuestMachine<Vulkan> m;
    CreateTargets(m);
    m.Call("nvnTextureFinalize", {kFirst});
    m.Call("nvnTextureFinalize", {kSecond});
    constexpr auto region = kBuilder + 128, source = kStorage + 0x8000, output = kStorage + 0x9000;
    auto* bytes = m.arena->Base();
    for (u64 target : {4u, 2u}) {
        CAPTURE(target);
        m.Call("nvnTextureBuilderSetTarget", {kBuilder, target});
        m.Call("nvnTextureBuilderSetSize3D", {kBuilder, 16, 16, 4});
        m.Call("nvnTextureBuilderSetStorage", {kBuilder, kPool, 0});
        REQUIRE(m.Call("nvnTextureInitialize", {kFirst, kBuilder}) == 1);
        std::memset(bytes + kStorage, 0x5a, 4096);
        std::memset(bytes + output, 0xa5, 4096);
        for (u32 i = 0; i < 1024; ++i) {
            bytes[source + i] = static_cast<u8>(i * 3 + i / 64);
        }
        m.Call("nvnCommandBufferBeginRecording", {kCommand});
        const auto upload = m.Lookup("nvnCommandBufferCopyBufferToTexture");
        for (const i32 z : {-1, 4}) {
            REQUIRE(m.arena->Write(region, std::array<i32, 6>{0, 0, z, 16, 16, 1}));
            m.Run(upload, {kCommand, kGpu + 0x8000, kFirst, 0, region});
            CHECK(m.error == Error::Unsupported);
        }
        REQUIRE(m.arena->Write(region, std::array<i32, 6>{0, 0, 2, 16, 16, 1}));
        m.Call("nvnCommandBufferCopyBufferToTexture", {kCommand, kGpu + 0x8000, kFirst, 0, region});
        m.Call("nvnCommandBufferBarrier", {kCommand, 0x12});
        for (i32 z = 0; z < 4; ++z) {
            REQUIRE(m.arena->Write(region, std::array<i32, 6>{0, 0, z, 16, 16, 1}));
            m.Call("nvnCommandBufferCopyTextureToBuffer",
                   {kCommand, kFirst, 0, region, kGpu + 0x9000 + 1024 * static_cast<u64>(z)});
        }
        const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
        REQUIRE(m.arena->Write(region, list));
        m.Call("nvnQueueSubmitCommands", {kQueue, 1, region});
        m.Call("nvnQueueFinish", {kQueue});
        for (u32 i = 0; i < 4096; ++i) {
            REQUIRE(bytes[output + i] == (i / 1024 == 2 ? bytes[source + i % 1024] : 0x5a));
        }
        CHECK(bytes[kStorage + (target == 4 ? 2048 : 1024)] == bytes[source]);
        REQUIRE(m.arena->Write(region, std::array<i32, 6>{0, 0, 0, 16, 16, 4}));
        m.Call("nvnTextureReadTexels", {kFirst, 0, region, kReadStorage});
        CHECK(std::memcmp(bytes + kReadStorage, bytes + output, 4096) == 0);
        m.Call("nvnDeviceFinalizeCommandHandle", {kDevice, list});
        m.Call("nvnTextureFinalize", {kFirst});
    }
    CHECK(m.trace.completions == 2);
}

TEST_CASE("A64 resolves all four stored samples and restores single-sample rendering") {
    GuestMachine<Vulkan> m;
    CreateTargets(m);
    constexpr u64 grid = kSecond + 0x200, many = grid + 0x200;
    m.Call("nvnTextureBuilderSetStorage", {kBuilder, kPool, 8192});
    m.Call("nvnTextureBuilderSetSize2D", {kBuilder, 16, 12});
    REQUIRE(m.Call("nvnTextureInitialize", {grid, kBuilder}) == 1);
    m.Call("nvnTextureBuilderSetTarget", {kBuilder, 5});
    m.Call("nvnTextureBuilderSetSamples", {kBuilder, 4});
    m.Call("nvnTextureBuilderSetSize2D", {kBuilder, 8, 6});
    REQUIRE(m.Call("nvnTextureInitialize", {many, kBuilder}) == 1);
    REQUIRE(m.arena->Write<u32>(kStorage + 508, 0xa5a5a5a5));
    const auto before = m.trace.Resolve(PoolId{1}, 0, 512);
    REQUIRE(before);
    std::array<u32, 16 * 12> samples{};
    constexpr std::array pattern{0xf9000000u, 0xfb010101u, 0xfd020302u, 0xfe060603u};
    for (u32 y = 0; y < 12; ++y) {
        for (u32 x = 0; x < 16; ++x) {
            samples[y * 16 + x] = pattern[y % 2 * 2 + x % 2] + 4 * (y / 2 * 8 + x / 2);
        }
    }
    REQUIRE(m.arena->Write(kStorage + 0x4000, samples));
    REQUIRE(m.arena->Write(kBuilder, std::array{0, 0, 0, 16, 12, 1}));
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferCopyBufferToTexture", {kCommand, kGpu + 0x4000, grid, 0, kBuilder});
    const auto bind = [&](u64 target) {
        REQUIRE(m.arena->Write(kBuilder, target));
        m.Call("nvnCommandBufferSetRenderTargets", {kCommand, 1, kBuilder});
    };
    const auto clear = [&](std::array<f32, 4> color) {
        REQUIRE(m.arena->Write(kBuilder, color));
        m.Call("nvnCommandBufferClearColor", {kCommand, 0, kBuilder, 15});
    };
    const auto read = [&](u64 texture, u64 offset) {
        REQUIRE(m.arena->Write(kBuilder, std::array{0, 0, 0, 8, 6, 1}));
        m.Call("nvnCommandBufferCopyTextureToBuffer", {kCommand, texture, 0, kBuilder, kGpu + offset});
    };
    bind(many);
    m.Call("nvnMultisampleStateSetDefaults", {kBuilder});
    m.Call("nvnMultisampleStateSetSamples", {kBuilder, 4});
    m.Call("nvnCommandBufferBindMultisampleState", {kCommand, kBuilder});
    m.Call("nvnCommandBufferDownsample", {kCommand, many, kFirst});
    read(kFirst, 0x5000);
    m.Call("nvnCommandBufferSetScissor", {kCommand, 2, 1, 3, 4});
    clear({1, 0, 0, 1});
    m.Call("nvnCommandBufferBarrier", {kCommand, 0x12});
    m.Call("nvnTextureViewSetDefaults", {kBuilder});
    m.Call("nvnCommandBufferDownsampleTextureView", {kCommand, many, kBuilder, kFirst, kBuilder});
    read(kFirst, 0x5100);
    REQUIRE(m.arena->Write(kBuilder, std::array{0, 0, 0, 16, 12, 1}));
    m.Call("nvnCommandBufferCopyTextureToBuffer", {kCommand, grid, 0, kBuilder, kGpu + 0x6000});
    m.Call("nvnCommandBufferSetScissor", {kCommand, 0, 0, 8, 6});
    clear({0, 1, 0, 1});
    m.Call("nvnCommandBufferTiledDownsample", {kCommand, many, kFirst});
    read(kFirst, 0x5200);
    REQUIRE(m.arena->Write(kBuilder, std::array{0, 0, 0, 8, 6, 1}));
    REQUIRE(m.arena->Write(kBuilder + 32, std::array{1.f, 0.f, 1.f, 0.f}));
    m.Call("nvnCommandBufferClearTexture", {kCommand, many, 0, kBuilder, kBuilder + 32, 6});
    m.Call("nvnTextureViewSetDefaults", {kBuilder});
    m.Call("nvnCommandBufferTiledDownsampleTextureView", {kCommand, many, kBuilder, kFirst, kBuilder});
    read(kFirst, 0x5300);
    m.Call("nvnMultisampleStateSetDefaults", {kBuilder});
    m.Call("nvnCommandBufferBindMultisampleState", {kCommand, kBuilder});
    bind(kSecond);
    clear({1, 0, 1, 1});
    read(kSecond, 0x5400);
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    CHECK(m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand}) == 2220);
    REQUIRE(m.arena->Write(kBuilder, list));
    m.Call("nvnTextureFinalize", {many});
    m.Call("nvnTextureFinalize", {grid});
    m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
    m.Drain();
    REQUIRE(m.trace.completions == 1);
    const auto after = m.trace.Resolve(PoolId{1}, 0, 512);
    REQUIRE(after);
    CHECK(after->generation > before->generation);
    m.trace.renderer->WillRead({kStorage, 512});
    CHECK(m.arena->Read<u32>(kStorage) == 0xffff0000u);
    CHECK(m.arena->Read<u32>(kStorage + 508) == 0xa5a5a5a5u);
    const auto inside = [](u32 x, u32 y) { return x >= 2 && x < 5 && y >= 1 && y < 5; };
    for (u32 i = 0; i < samples.size(); ++i) {
        const auto expected = inside(i % 16 / 2, i / 32) ? 0xff0000ffu : samples[i];
        REQUIRE(m.arena->Read<u32>(kStorage + 0x6000 + i * 4) == expected);
    }
    for (u32 i = 0; i < 48; ++i) {
        const auto average = 0xfc020202u + 4 * i;
        const auto pixel = kStorage + 0x5000 + i * 4;
        REQUIRE(m.arena->Read<u32>(pixel) == average);
        REQUIRE(m.arena->Read<u32>(pixel + 0x100) == (inside(i % 8, i / 8) ? 0xff0000ffu : average));
        REQUIRE(m.arena->Read<u32>(pixel + 0x200) == 0xff00ff00u);
        REQUIRE(m.arena->Read<u32>(pixel + 0x300) == 0xffff0000u);
        REQUIRE(m.arena->Read<u32>(pixel + 0x400) == 0xffff00ffu);
    }
}

TEST_CASE("Vulkan rejects malformed four-sample resolves before writing") {
    GuestMachine<Vulkan> m;
    CreateTargets(m);
    const auto source = m.trace.Resolve(PoolId{1}, 0, 1024);
    const auto destination = m.trace.Resolve(PoolId{1}, 4096, 512);
    REQUIRE(source);
    REQUIRE(destination);
    ImageRegion from{{*source, Format::Rgba8Unorm, {8, 6}, BlockLinear{1, 0}}, {0, 0, 8, 6}};
    from.image.samples = 4;
    ImageRegion to{{*destination, Format::Rgba8Unorm, {8, 6}, BlockLinear{}}, {0, 0, 8, 6}};
    CopyCall copy{};
    SECTION("mirrored") {
        copy.mirror_y = true;
    }
    SECTION("filtered") {
        copy.linear_filter = true;
    }
    SECTION("partial") {
        from.region.width = to.region.width = 4;
    }
    SECTION("scaled") {
        to.image.extent.height = to.region.height = 2;
    }
    SECTION("aliased") {
        to.image.storage = *source;
    }
    SECTION("stale") {
        ++from.image.storage.generation;
    }
    SECTION("multisample destination") {
        to.image.samples = 4;
    }
    copy.source = from;
    copy.destination = to;
    REQUIRE(m.arena->Write<u32>(kStorage, 0xffffffffu));
    std::memset(m.arena->Base() + kStorage + 4096, 0xa5, 512);
    m.trace.renderer->Copy(copy);
    REQUIRE(m.trace.renderer->Failure());
    CHECK_FALSE(m.trace.renderer->NextCompletion());
    CHECK(m.arena->Read<u32>(kStorage) == 0xffffffffu);
    CHECK(m.arena->Read<u32>(kStorage + 4096) == 0xa5a5a5a5u);
}

TEST_CASE("Vulkan refuses invalid buffer layouts without writing the destination") {
    GuestMachine<Vulkan> m;
    CreateTargets(m);
    const auto texture = m.Image(kFirst);
    REQUIRE(texture);
    const auto buffer = m.trace.Resolve(PoolId{1}, 0x8000, 24);
    REQUIRE(buffer);
    const ImageRegion image{texture->value, {0, 0, 3, 2}};
    CopyCall copy{{}, image, *buffer};
    SECTION("short row") {
        copy.buffer_row_stride = 11;
    }
    SECTION("undersized destination") {
        copy.buffer_row_stride = 13;
    }
    SECTION("overflowing pitch") {
        copy.buffer_row_stride = ~u64{};
    }
    SECTION("mirror on a buffer-only transfer") {
        const auto source = m.trace.Resolve(PoolId{1}, 0x9000, 24);
        REQUIRE(source);
        copy.source = *source;
        copy.mirror_y = true;
    }
    std::memset(m.arena->Base() + kStorage + 0x8000, 0xa5, 24);
    m.trace.renderer->Copy(copy);
    REQUIRE(m.trace.renderer->Failure());
    CHECK_FALSE(m.trace.renderer->NextCompletion());
    for (u64 i = 0; i < 24; ++i) {
        CHECK(m.arena->Read<u8>(kStorage + 0x8000 + i) == 0xa5);
    }
}

TEST_CASE("Amberlith ClearAndRead returns every RGBA8 pixel after Vulkan completion", "[.amberlith]") {
    GuestMachine<Vulkan> m;
    BringUp(m);
    const auto check = [&](u64 rgba, u32 expected) {
        const auto pixels = ClearAndRead(m, rgba);
        os::memory::Pins pins{*m.arena};
        const auto* data = pins.Access(pixels, 64 * 64 * 4, P::Read);
        REQUIRE(data);
        u32 wrong{};
        for (u32 i = 0; i < 64 * 64; ++i) {
            u32 pixel;
            std::memcpy(&pixel, data + 4 * i, 4);
            wrong += pixel != expected;
        }
        CAPTURE(expected, pixels, wrong);
        CHECK(wrong == 0);
    };
    check(0x33da40, 0xff0000ff);
    check(0x33da20, 0xff000080);
    CHECK(m.trace.completions == 2);
}

TEST_CASE_METHOD(GraphicsFixture<Vulkan>, "A64 Maxwell texel fetch reads a tagged texture at native scale") {
    constexpr u64 load_handle = 0x4c98078800a70006, fetch = 0xdd000007a0670400;
    constexpr std::array fragment{kSchedule, Mov(4, 0), Mov(5, 0), load_handle, kSchedule, fetch, kExit};
    REQUIRE(m.arena->Write(kReadStorage + 512 + 128, fragment));
    REQUIRE(m.Call("nvnProgramSetShaders", {kProgram, 2, kPairs}) == 1);
    RegisterTextures();
    const auto handle = m.Call("nvnDeviceGetTexelFetchHandle", {kDevice, 8});
    constexpr u32 texel = 0xff1a72b3;
    REQUIRE(m.arena->Write(kStorage + 0x4000, std::array<u32, 48>{texel}));
    constexpr auto region = kBuilder + 128;
    REQUIRE(m.arena->Write(region, std::array<i32, 6>{0, 0, 0, 8, 6, 1}));
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferCopyBufferToTexture", {kCommand, kGpu + 0x4000, kSecond, 0, region});
    m.Call("nvnCommandBufferBarrier", {kCommand, 0x12});
    Target(kFirst);
    BindScene();
    m.Call("nvnCommandBufferBindTexture", {kCommand, 1, 1, handle});
    m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
    m.Call("nvnCommandBufferBarrier", {kCommand, 0x12});
    m.Call("nvnCommandBufferCopyTextureToBuffer", {kCommand, kFirst, 0, region, kGpu + 0x8000});
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    m.Call("nvnProgramFinalize", {kProgram});
    for (u32 pass : {1u, 2u}) {
        Submit(list);
        REQUIRE_FALSE(m.error);
        m.Call("nvnQueueFinish", {kQueue});
        REQUIRE(m.trace.completions == pass);
        for (u32 y = 0; y < 6; ++y) {
            for (u32 x = 0; x < 8; ++x) {
                const bool inside = (2 * x + 1) * 6 + (2 * y + 1) * 8 < 2 * 8 * 6;
                CHECK(m.arena->Read<u32>(kStorage + 0x8000 + 4 * (8 * y + x)) == (inside ? texel : 0u));
            }
        }
    }
}

TEST_CASE_METHOD(GraphicsFixture<Vulkan>, "Amberlith scene stages need descriptors on lavapipe",
                 "[.amberlith]") {
    std::ifstream file("amberlith.nro", std::ios::binary);
    for (u32 i : {0u, 1u}) {
        file.seekg((i ? 0x3522c0 : 0x3525c0) + 0x100);
        REQUIRE(file.read(reinterpret_cast<char*>(m.arena->Base() + kReadStorage + 512 * i), 512));
    }
    REQUIRE(m.Call("nvnProgramSetShaders", {kProgram, 2, kPairs}) == 1);
    const auto [red, green] = RegisterTextures();
    m.pins.emplace(*m.arena);
    const auto* program = m.guest.FindProgram(kProgram);
    REQUIRE(program);
    for (u32 i : {0u, 1u}) {
        const auto& stage = *program->stages[i];
        const auto caps = m.trace.Get().ShaderCaps(stage.stage);
        REQUIRE(caps);
        const auto request = stage.Request(*caps, {});
        REQUIRE(request);
        const auto translated = shader::Translate(*request);
        REQUIRE(translated.has_value());
        REQUIRE(translated->resources.size() == (i ? 3 : 1));
        for (const auto& resource : translated->resources) {
            CHECK(resource.set == i);
            if (resource.binding == 34) {
                const auto& texture = std::get<shader::Texture>(resource.source);
                CHECK(i == 1);
                CHECK(texture.handle.bank == 2);
                CHECK(texture.handle.byte_offset == 40);
            } else {
                const auto& buffer = std::get<shader::UniformBuffer>(resource.source);
                CHECK(buffer.bank == resource.binding);
                CHECK_FALSE(buffer.storage_descriptor);
                CHECK(buffer.bytes == (i ? (buffer.bank == 2 ? 48 : 32) : 16));
            }
        }
    }
    m.pins.reset();
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    for (u64 stages : {1u, 2u, 3u}) {
        m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, stages});
    }
    CHECK(m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand}) == 384);
    Target(kFirst);
    m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 6});
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    REQUIRE(m.error == Error::Unsupported);
    REQUIRE(m.trace.completions == 0);
    constexpr auto output = kSecond + 0x200;
    m.Call("nvnDeviceSetWindowOriginMode", {kDevice, 1});
    m.Call("nvnDeviceSetDepthMode", {kDevice, 1});
    m.Call("nvnTextureBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnTextureBuilderSetDefaults", {kBuilder});
    m.Call("nvnTextureBuilderSetSize2D", {kBuilder, 8, 6});
    m.Call("nvnTextureBuilderSetFormat", {kBuilder, 0x25});
    m.Call("nvnTextureBuilderSetStorage", {kBuilder, kPool, 8192});
    REQUIRE(m.Call("nvnTextureInitialize", {output, kBuilder}) == 1);
    constexpr auto corner = [](f32 x, f32 y) {
        return std::array<f32, 9>{x, y, 0.5f, x + 1, 1 - y, 0, 0, 1, 1};
    };
    constexpr std::array quad{corner(-1, 1), corner(0, 1), corner(0, 0),
                              corner(-1, 1), corner(0, 0), corner(-1, 0)};
    REQUIRE(m.arena->Write(kStorage + 0x3000, quad));
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    for (auto texture : {kFirst, kSecond}) {
        Target(texture);
        REQUIRE(m.arena->Write(kBuilder, std::array<f32, 4>{texture == kFirst ? 1.f : 0.f,
                                                            texture == kSecond ? 1.f : 0.f, 0, 1}));
        m.Call("nvnCommandBufferClearColor", {kCommand, 0, kBuilder, 15});
    }
    m.Call("nvnCommandBufferBarrier", {kCommand, 0x12});
    Target(output);
    m.Call("nvnCommandBufferBindTexture", {kCommand, 1, 0, green});
    m.Call("nvnCommandBufferBindTexture", {kCommand, 1, 1, red});
    BindScene();
    constexpr std::array formats{0x22u, 0x16u, 0x2eu}, offsets{0u, 12u, 20u};
    for (u32 i = 0; i < 3; ++i) {
        m.Call("nvnVertexAttribStateSetDefaults", {kBuilder + 4 * i});
        m.Call("nvnVertexAttribStateSetFormat", {kBuilder + 4 * i, formats[i], offsets[i]});
    }
    m.Call("nvnCommandBufferBindVertexAttribState", {kCommand, 3, kBuilder});
    m.Call("nvnVertexStreamStateSetDefaults", {kBuilder});
    m.Call("nvnVertexStreamStateSetStride", {kBuilder, sizeof(quad.front())});
    m.Call("nvnCommandBufferBindVertexStreamState", {kCommand, 1, kBuilder});
    m.Call("nvnCommandBufferBindVertexBuffer", {kCommand, 0, kGpu + 0x3000, sizeof(quad)});
    for (u32 i = 0; i < 4; ++i) {
        const u64 move = 0x4000 + 256 * i, paint = 0x5000 + 256 * i;
        REQUIRE(m.arena->Write(kStorage + move, std::array<f32, 4>{i % 2 ? 1.f : 0.f, i > 1 ? -1.f : 0.f}));
        REQUIRE(m.arena->Write(kStorage + paint, std::array<f32, 4>{1, 1, 0, 1}));
        REQUIRE(m.arena->Write(kStorage + paint + 16, std::array<u32, 4>{i < 2 ? 0 : i - 1}));
        m.Call("nvnCommandBufferBindUniformBuffer", {kCommand, 0, 0, kGpu + move, 16});
        m.Call("nvnCommandBufferBindUniformBuffer", {kCommand, 1, 0, kGpu + paint, 32});
        if (i == 1) {
            m.Call("nvnCommandBufferBindTexture", {kCommand, 1, 0, red});
            m.Call("nvnCommandBufferBindTexture", {kCommand, 1, 1, green});
        }
        m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 6});
    }
    m.Call("nvnCommandBufferBarrier", {kCommand, 0x12});
    REQUIRE(m.arena->Write(kBuilder, std::array<i32, 6>{0, 0, 0, 8, 6, 1}));
    m.Call("nvnCommandBufferCopyTextureToBuffer", {kCommand, output, 0, kBuilder, kGpu + 0x8000});
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    m.Call("nvnProgramFinalize", {kProgram});
    for (u32 pass : {1u, 2u}) {
        Submit(list);
        REQUIRE_FALSE(m.error);
        m.Call("nvnQueueFinish", {kQueue});
        REQUIRE(m.trace.completions == pass);
        constexpr std::array colors{0xff0000ffu, 0xff00ff00u, 0xffff0000u, 0xff00ffffu};
        for (u32 y = 0; y < 6; ++y) {
            for (u32 x = 0; x < 8; ++x) {
                CAPTURE(pass, x, y);
                REQUIRE(m.arena->Read<u32>(kStorage + 0x8000 + 4 * (8 * y + x)) ==
                        colors[2 * (y / 3) + x / 4]);
            }
        }
    }
}

TEST_CASE_METHOD(GraphicsFixture<Vulkan>, "A64 attachment discards and numbered bounds survive submission") {
    constexpr u64 depth = 0x2000;
    m.Call("nvnTextureFinalize", {kSecond});
    m.Call("nvnTextureBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnTextureBuilderSetDefaults", {kBuilder});
    m.Call("nvnTextureBuilderSetFlags", {kBuilder, 0x40});
    m.Call("nvnTextureBuilderSetSize2D", {kBuilder, 8, 6});
    m.Call("nvnTextureBuilderSetFormat", {kBuilder, 0x34});
    m.Call("nvnTextureBuilderSetStorage", {kBuilder, kPool, depth});
    REQUIRE(m.Call("nvnTextureInitialize", {kSecond, kBuilder}) == 1);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 3});
    REQUIRE(m.arena->Write(kBuilder, kFirst));
    m.Call("nvnCommandBufferSetRenderTargets", {kCommand, 1, kBuilder, 0, kSecond});
    m.Call("nvnCommandBufferClearDepthStencil", {kCommand, 1}, 0.f);
    REQUIRE(m.arena->Write(kBuilder, std::array<f32, 4>{0, 1, 0, 1}));
    m.Call("nvnCommandBufferClearColor", {kCommand, 0, kBuilder, 15});
    m.Call("nvnCommandBufferDiscardColor", {kCommand, 0});
    m.Call("nvnCommandBufferDiscardDepthStencil", {kCommand});
    REQUIRE(m.arena->Write(kBuilder, std::array<f32, 4>{0, 0, 1, 1}));
    m.Call("nvnCommandBufferClearColor", {kCommand, 0, kBuilder, 15});
    m.Call("nvnCommandBufferClearDepthStencil", {kCommand, 1}, 1.f);
    m.Call("nvnDepthStencilStateSetDefaults", {kBuilder});
    m.Call("nvnDepthStencilStateSetDepthTestEnable", {kBuilder, 1});
    m.Call("nvnCommandBufferBindDepthStencilState", {kCommand, kBuilder});
    REQUIRE(m.arena->Write(kBuilder, std::array<i32, 4>{2, 1, 3, 3}));
    m.Call("nvnCommandBufferSetScissors", {kCommand, 0, 1, kBuilder});
    REQUIRE(m.arena->Write(kBuilder, std::array<f32, 4>{1.75f, 1, 4, 4}));
    m.Call("nvnCommandBufferSetViewports", {kCommand, 0, 1, kBuilder});
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    REQUIRE_FALSE(m.error);
    bool upper_left = false;
    SECTION("Lower left") {}
    SECTION("Upper left") {
        m.Call("nvnDeviceSetWindowOriginMode", {kDevice, 1});
        upper_left = true;
    }
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
    REQUIRE(m.arena->Write(kBuilder, std::array<i32, 6>{0, 0, 0, 8, 6, 1}));
    m.Call("nvnCommandBufferCopyTextureToBuffer", {kCommand, kFirst, 0, kBuilder, kGpu + 0x4000});
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    REQUIRE_FALSE(m.error);
    m.Call("nvnQueueFinish", {kQueue});
    REQUIRE(m.trace.completions == 2);
    for (u32 y = 0; y < 6; ++y) {
        for (u32 x = 0; x < 8; ++x) {
            CAPTURE(x, y);
            const bool clipped = x < 2 || x >= 5 || y < 1 || y >= 4;
            const bool inside = !clipped && (upper_left ? x <= y : x + y < 6);
            REQUIRE(m.arena->Read<u32>(kStorage + 0x4000 + (8 * y + x) * 4) ==
                    (inside ? 0xff0000ffu : 0xffff0000u));
            REQUIRE(m.arena->Read<f32>(kStorage + depth + y * 128 + x * 4) == (inside ? 0.f : 1.f));
        }
    }
}

TEST_CASE_METHOD(GraphicsFixture<Vulkan>, "A64 ZCull round trips preserve depth tests and later writes") {
    constexpr u64 depth = 0x2000, saved = 0x4000, copy = 0x5000, after = 0x6000;
    m.Call("nvnTextureFinalize", {kSecond});
    m.Call("nvnTextureBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnTextureBuilderSetDefaults", {kBuilder});
    m.Call("nvnTextureBuilderSetFlags", {kBuilder, 0x40});
    m.Call("nvnTextureBuilderSetSize2D", {kBuilder, 8, 6});
    m.Call("nvnTextureBuilderSetFormat", {kBuilder, 0x34});
    m.Call("nvnTextureBuilderSetStorage", {kBuilder, kPool, depth});
    REQUIRE(m.Call("nvnTextureInitialize", {kSecond, kBuilder}) == 1);
    const auto size = m.Call("nvnTextureGetZCullStorageSize", {kSecond});
    REQUIRE(size == 256);
    constexpr u64 payload = 2 * sizeof(f32);
    REQUIRE(m.arena->Write(kStorage + saved + payload, 0xa55aa55au));
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 3});
    REQUIRE(m.arena->Write(kBuilder, kFirst));
    m.Call("nvnCommandBufferSetRenderTargets", {kCommand, 1, kBuilder, 0, kSecond});
    m.Call("nvnCommandBufferSetViewport", {kCommand, 0, 0, 8, 6});
    REQUIRE(m.arena->Write(kBuilder, std::array<f32, 4>{0, 0, 1, 1}));
    m.Call("nvnCommandBufferClearColor", {kCommand, 0, kBuilder, 15});
    m.Call("nvnCommandBufferClearDepthStencil", {kCommand, 1}, 1.f);
    m.Call("nvnCommandBufferSaveZCullData", {kCommand, kGpu + saved, payload});
    m.Call("nvnCommandBufferCopyBufferToBuffer", {kCommand, kGpu + saved, kGpu + copy, payload, 0});
    m.Call("nvnCommandBufferBarrier", {kCommand, 0x81});
    bool changed = false;
    SECTION("Unchanged depth passes LESS") {}
    SECTION("An intervening clear rejects the same fragments") {
        changed = true;
        m.Call("nvnCommandBufferClearDepthStencil", {kCommand, 1}, 0.f);
    }
    m.Call("nvnCommandBufferRestoreZCullData", {kCommand, kGpu + copy, payload});
    m.Call("nvnDepthStencilStateSetDefaults", {kBuilder});
    m.Call("nvnDepthStencilStateSetDepthTestEnable", {kBuilder, 1});
    m.Call("nvnCommandBufferBindDepthStencilState", {kCommand, kBuilder});
    m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
    m.Call("nvnCommandBufferSaveZCullData", {kCommand, kGpu + after, size});
    REQUIRE(m.arena->Write(kBuilder, std::array<i32, 6>{0, 0, 0, 8, 6, 1}));
    m.Call("nvnCommandBufferCopyTextureToBuffer", {kCommand, kFirst, 0, kBuilder, kGpu + 0x8000});
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    for (u32 pass : {1u, 2u}) {
        Submit(list);
        REQUIRE_FALSE(m.error);
        m.Call("nvnQueueFinish", {kQueue});
        REQUIRE(m.trace.completions == pass);
        using Bounds = std::array<f32, 2>;
        REQUIRE(m.arena->Read<Bounds>(kStorage + saved) == Bounds{1, 1});
        REQUIRE(m.arena->Read<u32>(kStorage + saved + payload) == 0xa55aa55au);
        REQUIRE(m.arena->Read<Bounds>(kStorage + copy) == Bounds{1, 1});
        REQUIRE(m.arena->Read<Bounds>(kStorage + after) == Bounds{0, changed ? 0.f : 1.f});
        for (u32 y = 0; y < 6; ++y) {
            for (u32 x = 0; x < 8; ++x) {
                CAPTURE(pass, x, y);
                const bool inside = !changed && (2 * x + 1) * 6 + (2 * y + 1) * 8 < 2 * 8 * 6;
                REQUIRE(m.arena->Read<u32>(kStorage + 0x8000 + (8 * y + x) * 4) ==
                        (inside ? 0xff0000ffu : 0xffff0000u));
                REQUIRE(m.arena->Read<f32>(kStorage + depth + y * 128 + x * 4) ==
                        (changed || inside ? 0.f : 1.f));
            }
        }
    }
}

TEST_CASE_METHOD(GraphicsFixture<Vulkan>, "A64 draws inherit the bound program and D32F target together") {
    constexpr u64 kDepthOffset = 0x2000;
    m.Call("nvnTextureFinalize", {kSecond});
    m.Call("nvnTextureBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnTextureBuilderSetDefaults", {kBuilder});
    m.Call("nvnTextureBuilderSetFlags", {kBuilder, 0x40});
    m.Call("nvnTextureBuilderSetSize2D", {kBuilder, 8, 6});
    m.Call("nvnTextureBuilderSetFormat", {kBuilder, 0x34});
    m.Call("nvnTextureBuilderSetStorage", {kBuilder, kPool, kDepthOffset});
    REQUIRE(m.Call("nvnTextureInitialize", {kSecond, kBuilder}) == 1);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 3});
    REQUIRE(m.arena->Write(kBuilder, kFirst));
    m.Call("nvnCommandBufferSetRenderTargets", {kCommand, 1, kBuilder, 0, kSecond});
    m.Call("nvnCommandBufferSetViewport", {kCommand, 0, 0, 8, 6});
    m.Call("nvnCommandBufferClearDepthStencil", {kCommand, 1}, 1.f);
    m.Call("nvnDepthStencilStateSetDefaults", {kBuilder});
    m.Call("nvnDepthStencilStateSetDepthTestEnable", {kBuilder, 1});
    m.Call("nvnCommandBufferBindDepthStencilState", {kCommand, kBuilder});
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    REQUIRE_FALSE(m.error);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    REQUIRE_FALSE(m.error);
    m.Call("nvnQueueFinish", {kQueue});
    REQUIRE(m.trace.completions == 2);
    for (u32 y = 0; y < 6; ++y) {
        for (u32 x = 0; x < 8; ++x) {
            const bool inside = (2 * x + 1) * 6 + (2 * y + 1) * 8 < 2 * 8 * 6;
            REQUIRE(m.arena->Read<f32>(kStorage + kDepthOffset + y * 128 + x * 4) == (inside ? 0.f : 1.f));
        }
    }
}

TEST_CASE_METHOD(GraphicsFixture<Vulkan>, "Amberlith Grow refills an interrupted A64 draw on lavapipe",
                 "[.amberlith]") {
    constexpr u64 image = 0x400000, grow = image + 0x1882a40, kit = kData + 0x7000;
    constexpr u64 procs = kit + 0x100, callback = image + 0xf0da0;
    std::ifstream input{"amberlith.nro", std::ios::binary};
    std::vector<u8> code(0x10000);
    input.seekg(0xf0000);
    REQUIRE(input.read(reinterpret_cast<char*>(code.data()), static_cast<std::streamsize>(code.size())));
    REQUIRE(m.arena->Map(image + 0xf0000, 0x10000, T::Code, P::ReadExecute, code).Ok());
    REQUIRE(m.process->Map({image + 0xf0000, 0x10000, {}}));
    REQUIRE(m.arena->Map(image + 0x1870000, 0x20000, T::Normal, P::ReadWrite).Ok());
    constexpr u64 pool = kPool + 0x800, storage = 0x70000;
    REQUIRE(m.arena->Map(storage, 0x10000, T::Normal, P::ReadWrite).Ok());
    m.Call("nvnMemoryPoolBuilderSetDefaults", {kBuilder});
    m.Call("nvnMemoryPoolBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, storage, 0x10000});
    m.Call("nvnMemoryPoolBuilderSetFlags", {kBuilder, 0x21});
    REQUIRE(m.Call("nvnMemoryPoolInitialize", {pool, kBuilder}) == 1);
    REQUIRE(m.arena->Write(grow, kit));
    REQUIRE(m.arena->Write(kit + 8, procs));
    REQUIRE(m.arena->Write(kit + 0x38, pool));
    REQUIRE(m.arena->Write(kit + 0x40, u64{0x10000}));
    REQUIRE(m.arena->Write(procs + 0x130, m.Lookup("nvnCommandBufferAddCommandMemory")));
    m.Call("nvnCommandBufferAddCommandMemory", {kCommand, pool, 0, 0x2000});
    m.Call("nvnCommandBufferAddControlMemory", {kCommand, kData + 0x6000, 4096});
    m.Call("nvnCommandBufferSetMemoryCallback", {kCommand, callback});
    m.Call("nvnCommandBufferSetMemoryCallbackData", {kCommand, grow});
    for (const auto name : {"nvnCommandBufferSetCommandMemoryCallbackEnabled",
                            "nvnCommandBufferSetControlMemoryCallbackEnabled"}) {
        m.Call(name, {kCommand, 0});
        m.Call(name, {kCommand, 1});
    }
    REQUIRE(m.Call("nvnCommandBufferGetMemoryCallback", {kCommand}) == callback);
    REQUIRE(m.Call("nvnCommandBufferGetMemoryCallbackData", {kCommand}) == grow);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 3});
    Target(kFirst);
    m.Call("nvnCommandBufferResetCounter", {kCommand, 1});
    for (u32 i = 0; i < 256; ++i) {
        m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
    }
    CHECK(m.arena->Read<u32>(grow + 8) == 1);
    CHECK(m.arena->Read<u64>(grow + 16) == kCommand);
    CHECK(m.arena->Read<u32>(grow + 24) == 0);
    CHECK(m.arena->Read<u64>(grow + 32) == 512);
    CHECK(m.arena->Read<u64>(grow + 40) == grow);
    CHECK(m.Call("nvnCommandBufferGetCommandMemorySize", {kCommand}) == 0xe000);
    CHECK(m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand}) == 288);
    CHECK(m.Call("nvnCommandBufferGetCommandMemoryFree", {kCommand}) == 0xe000 - 288);
    m.Call("nvnCommandBufferReportCounter", {kCommand, 1, kGpu + 0x6000});
    m.Call("nvnCommandBufferBarrier", {kCommand, 0x12});
    REQUIRE(m.arena->Write(kBuilder, std::array<i32, 6>{0, 0, 0, 8, 6, 1}));
    m.Call("nvnCommandBufferCopyTextureToBuffer", {kCommand, kFirst, 0, kBuilder, kGpu + 0x8000});
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    REQUIRE_FALSE(m.error);
    m.Call("nvnQueueFinish", {kQueue});
    CHECK(m.arena->Read<u64>(kStorage + 0x6000) == 256 * 24);
    for (u32 y = 0; y < 6; ++y) {
        for (u32 x = 0; x < 8; ++x) {
            const bool inside = (2 * x + 1) * 6 + (2 * y + 1) * 8 < 2 * 8 * 6;
            CHECK(m.arena->Read<u32>(kStorage + 0x8000 + 4 * (y * 8 + x)) == (inside ? 0xff0000ffu : 0u));
        }
    }
}

TEST_CASE_METHOD(GraphicsFixture<Vulkan>, "A64 reports the samples of a whole quad and none after reset") {
    constexpr u64 address = kGpu + 0x6000;
    constexpr u64 page = kStorage + 0x6000;
    m.Call("nvnTextureFinalize", {kFirst});
    m.Call("nvnTextureBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnTextureBuilderSetDefaults", {kBuilder});
    m.Call("nvnTextureBuilderSetSize2D", {kBuilder, 64, 64});
    m.Call("nvnTextureBuilderSetFormat", {kBuilder, 0x25});
    m.Call("nvnTextureBuilderSetStorage", {kBuilder, kPool, 0});
    REQUIRE(m.Call("nvnTextureInitialize", {kFirst, kBuilder}) == 1);
    REQUIRE(m.arena->Write(kStorage + 0x7000, std::array<u16, 6>{0, 1, 2, 1, 3, 2}));
    std::fill_n(m.arena->Base() + page, 48, 0xa5);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 3});
    REQUIRE(m.arena->Write(kBuilder, kFirst));
    m.Call("nvnCommandBufferSetRenderTargets", {kCommand, 1, kBuilder});
    m.Call("nvnCommandBufferSetViewport", {kCommand, 0, 0, 16, 16});
    m.Call("nvnCommandBufferResetCounter", {kCommand, 1});
    m.Call("nvnCommandBufferDrawElements", {kCommand, 4, 1, 6, kGpu + 0x7000});
    m.Call("nvnCommandBufferReportCounter", {kCommand, 1, address});
    m.Call("nvnCommandBufferResetCounter", {kCommand, 1});
    m.Call("nvnCommandBufferReportCounter", {kCommand, 1, address + 16});
    REQUIRE(m.arena->Write(kBuilder, std::array<i32, 6>{0, 0, 0, 64, 64, 1}));
    m.Call("nvnCommandBufferCopyTextureToBuffer", {kCommand, kFirst, 0, kBuilder, kGpu + 0x8000});
    const auto handle = m.Call("nvnCommandBufferEndRecording", {kCommand});
    Submit(handle);
    REQUIRE_FALSE(m.error);
    m.Call("nvnQueueFinish", {kQueue});
    CHECK(m.arena->Read<u64>(page) == 256);
    CHECK(m.arena->Read<u64>(page + 16) == 0);
    CHECK(*m.arena->Read<u64>(page + 8) < *m.arena->Read<u64>(page + 24));
    CHECK(m.arena->Read<u64>(page + 32) == 0xa5a5a5a5a5a5a5a5);
    for (u32 i = 0; i < 64 * 64; ++i) {
        CAPTURE(i);
        const bool covered = i % 64 < 16 && i / 64 < 16;
        REQUIRE(m.arena->Read<u32>(kStorage + 0x8000 + i * 4) == (covered ? 0xff0000ffu : 0u));
    }
}

TEST_CASE_METHOD(GraphicsFixture<Vulkan>, "A64 reports precise samples across draws and a queue reset") {
    constexpr u64 address = kGpu + 0x6000;
    constexpr u64 page = kStorage + 0x6000;
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 3});
    Target(kFirst);
    m.Call("nvnCommandBufferResetCounter", {kCommand, 1});
    m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
    m.Call("nvnCommandBufferReportCounter", {kCommand, 1, address});
    m.Call("nvnCommandBufferSetScissor", {kCommand, 0, 0, 2, 2});
    m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
    m.Call("nvnCommandBufferReportCounter", {kCommand, 1, address + 16});
    m.Call("nvnCommandBufferResetCounter", {kCommand, 1});
    m.Call("nvnCommandBufferReportCounter", {kCommand, 1, address + 32});
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    REQUIRE_FALSE(m.error);
    m.Call("nvnQueueFinish", {kQueue});
    CHECK(m.arena->Read<u64>(page) == 24);
    CHECK(m.arena->Read<u64>(page + 16) == 28);
    CHECK(m.arena->Read<u64>(page + 32) == 0);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    REQUIRE_FALSE(m.error);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferReportCounter", {kCommand, 1, address});
    const auto report = m.Call("nvnCommandBufferEndRecording", {kCommand});
    Submit(report);
    REQUIRE_FALSE(m.error);
    m.Call("nvnQueueFinish", {kQueue});
    CHECK(m.arena->Read<u64>(page) == 4);
    m.Call("nvnQueueFinalize", {kQueue});
    m.Call("nvnQueueBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnQueueBuilderSetDefaults", {kBuilder});
    REQUIRE(m.Call("nvnQueueInitialize", {kQueue, kBuilder}) == 1);
    Submit(report);
    REQUIRE_FALSE(m.error);
    m.Call("nvnQueueFinish", {kQueue});
    CHECK(m.arena->Read<u64>(page) == 0);
}

TEST_CASE_METHOD(GraphicsFixture<Vulkan>, "A64 raster discard suppresses samples until re-enabled") {
    constexpr u64 address = kGpu + 0x6000;
    constexpr u64 page = kStorage + 0x6000;
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 3});
    Target(kFirst);
    m.Call("nvnCommandBufferResetCounter", {kCommand, 1});
    for (u64 i = 0; i < 3; ++i) {
        m.Call("nvnCommandBufferSetRasterizerDiscard", {kCommand, i != 1});
        m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
        m.Call("nvnCommandBufferReportCounter", {kCommand, 1, address + 16 * i});
    }
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    REQUIRE_FALSE(m.error);
    m.Call("nvnQueueFinish", {kQueue});
    CHECK(m.arena->Read<u64>(page) == 0);
    CHECK(m.arena->Read<u64>(page + 16) == 24);
    CHECK(m.arena->Read<u64>(page + 32) == 24);
}

TEST_CASE_METHOD(GraphicsFixture<Vulkan>, "A64 rejects unknown counters and short report destinations") {
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Run(m.Lookup("nvnCommandBufferResetCounter"), {kCommand, 0});
    CHECK(m.error == Error::Unsupported);
    m.Run(m.Lookup("nvnCommandBufferReportCounter"), {kCommand, 2, kGpu});
    CHECK(m.error == Error::Unsupported);
    CHECK(m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand}) == 0);
    m.Call("nvnCommandBufferReportValue", {kCommand, 123, kGpu + 0x6000});
    m.Call("nvnCommandBufferReportCounter", {kCommand, 0, kGpu + 0xfff8});
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    CHECK(m.error == Error::Unsupported);
    m.Drain();
    CHECK(m.trace.completions == 0);
    CHECK(m.arena->Read<u32>(kStorage + 0x6000) == 0);
}

TEST_CASE_METHOD(GraphicsFixture<Vulkan>, "A64 reports two ordered words without changing padding") {
    constexpr u64 address = kGpu + 0x6000;
    constexpr u64 page = kStorage + 0x6000;
    std::fill_n(m.arena->Base() + page, 48, 0xa5);
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferReportValue", {kCommand, 0x5eed1234, address});
    m.Call("nvnCommandBufferReportValue", {kCommand, 0x0badf00d, address + 16});
    m.Call("nvnCommandBufferCopyBufferToBuffer", {kCommand, address, address + 64, 4});
    m.Call("nvnCommandBufferReportValue", {kCommand, 0xba5eba11, address + 64});
    m.Call("nvnCommandBufferCopyBufferToBuffer", {kCommand, address + 64, address + 80, 4});
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    REQUIRE_FALSE(m.error);
    CHECK(m.arena->Read<u32>(page) == 0xa5a5a5a5);
    m.Call("nvnQueueFinish", {kQueue});
    CHECK(m.arena->Read<u32>(page) == 0x5eed1234);
    CHECK(m.arena->Read<u32>(page + 16) == 0x0badf00d);
    CHECK(m.arena->Read<u32>(page + 4) == 0xa5a5a5a5);
    CHECK(m.arena->Read<u64>(page + 32) == 0xa5a5a5a5a5a5a5a5);
    CHECK(m.arena->Read<u32>(page + 80) == 0xba5eba11);
}

TEST_CASE_METHOD(GraphicsFixture<Vulkan>, "A64 reports device ticks on either side of a Maxwell draw") {
    constexpr u64 address = kGpu + 0x6000;
    constexpr u64 page = kStorage + 0x6000;
    std::fill_n(m.arena->Base() + page, 32, 0xa5);
    const auto before = m.Call("nvnDeviceGetCurrentTimestampInNanoseconds", {kDevice});
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 3});
    Target(kFirst);
    m.Call("nvnCommandBufferReportCounter", {kCommand, 0, address});
    m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
    m.Call("nvnCommandBufferReportCounter", {kCommand, 0, address + 16});
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    REQUIRE_FALSE(m.error);
    m.Call("nvnQueueFinish", {kQueue});
    const auto after = m.Call("nvnDeviceGetCurrentTimestampInNanoseconds", {kDevice});
    const auto first = m.Call("nvnDeviceGetTimestampInNanoseconds", {kDevice, page});
    const auto second = m.Call("nvnDeviceGetTimestampInNanoseconds", {kDevice, page + 16});
    CHECK(m.arena->Read<u64>(page) == 0);
    CHECK(m.arena->Read<u64>(page + 16) == 0);
    CHECK(first == *m.arena->Read<u64>(page + 8) * 625 / 384);
    CHECK(second == *m.arena->Read<u64>(page + 24) * 625 / 384);
    CHECK(before <= first);
    CHECK(first < second);
    CHECK(second <= after);
}

TEST_CASE_METHOD(GraphicsFixture<Vulkan>,
                 "A64 alpha comparisons and dynamic colors affect individual draws") {
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 3});
    Target(kFirst);
    m.Call("nvnColorStateSetDefaults", {kBuilder});
    const auto compare = [&](u64 mode) {
        m.Call("nvnColorStateSetAlphaTest", {kBuilder, mode});
        m.Call("nvnCommandBufferBindColorState", {kCommand, kBuilder});
    };
    constexpr u64 data = kBuilder + 64;
    u32 draws{};
    const auto draw = [&] {
        REQUIRE(m.arena->Write(data, std::array<f32, 4>{}));
        m.Call("nvnCommandBufferClearColor", {kCommand, 0, data, 15});
        m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
        REQUIRE(m.arena->Write(data, std::array<i32, 6>{0, 0, 0, 8, 6, 1}));
        m.Call("nvnCommandBufferCopyTextureToBuffer",
               {kCommand, kFirst, 0, data, kGpu + 0x8000 + 256 * draws});
        ++draws;
    };
    m.Call("nvnCommandBufferSetAlphaRef", {kCommand}, 1.f);
    for (u64 mode : {1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 5u}) {
        compare(mode);
        draw();
    }
    m.Call("nvnCommandBufferSetAlphaRef", {kCommand}, 0.5f);
    draw();
    m.Call("nvnColorStateSetBlendEnable", {kBuilder, 0, 1});
    compare(5);
    m.Call("nvnBlendStateSetDefaults", {data});
    m.Call("nvnBlendStateSetBlendFunc", {data, 0x61, 1, 0x63, 1});
    m.Call("nvnCommandBufferBindBlendState", {kCommand, data});
    for (f32 red : {0.f, 1.f}) {
        REQUIRE(m.arena->Write(data, std::array{red, 0.f, 0.f, 1.f}));
        m.Call("nvnCommandBufferSetBlendColor", {kCommand, data});
        draw();
    }
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    REQUIRE_FALSE(m.error);
    m.Call("nvnQueueFinish", {kQueue});
    constexpr u32 red = 0xff0000ff;
    constexpr std::array expected{0u, 0u, red, red, 0u, 0u, red, red, 0u, red, 0xff000000u, red};
    REQUIRE(draws == expected.size());
    for (u32 i = 0; i < draws; ++i) {
        for (u32 y = 0; y < 6; ++y) {
            for (u32 x = 0; x < 8; ++x) {
                CAPTURE(i, x, y);
                const bool inside = (2 * x + 1) * 6 + (2 * y + 1) * 8 < 2 * 8 * 6;
                const auto pixel = kStorage + 0x8000 + 256 * i + (y * 8 + x) * 4;
                REQUIRE(m.arena->Read<u32>(pixel) == (inside ? expected[i] : 0u));
            }
        }
    }
}

TEST_CASE_METHOD(GraphicsFixture<Vulkan>, "A64 program switches draw two translated Maxwell triangles") {
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 3});
    CHECK(m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand}) == 128);
    Target(kFirst);
    m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
    SetColor(0, 1);
    REQUIRE(m.Call("nvnProgramSetShaders", {kProgram, 1, kPairs + 16}) == 1);
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 2});
    m.Call("nvnProgramFinalize", {kProgram});
    m.Call("nvnMemoryPoolFinalize", {kShaders});
    REQUIRE(m.arena->Unmap(kReadStorage, 0x10000).Ok());
    Target(kSecond);
    m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
    m.Call("nvnCommandBufferBarrier", {kCommand, 0x12});
    REQUIRE(m.arena->Write(kBuilder, std::array<i32, 6>{0, 0, 0, 8, 6, 1}));
    for (u64 i : {0u, 1u}) {
        m.Call("nvnCommandBufferCopyTextureToBuffer",
               {kCommand, i ? kSecond : kFirst, 0, kBuilder, kGpu + 0x8000 + 256 * i});
    }
    const auto handle = m.Call("nvnCommandBufferEndRecording", {kCommand});
    for (u32 pass : {1u, 2u}) {
        Submit(handle);
        REQUIRE_FALSE(m.error);
        m.Call("nvnQueueFinish", {kQueue});
        REQUIRE(m.trace.completions == pass);
        for (u32 y = 0; y < 6; ++y) {
            for (u32 x = 0; x < 8; ++x) {
                CAPTURE(pass, x, y);
                const bool inside = (2 * x + 1) * 6 + (2 * y + 1) * 8 < 2 * 8 * 6;
                const u64 pixel = kStorage + 0x8000 + (y * 8 + x) * 4;
                REQUIRE(m.arena->Read<u32>(pixel) == (inside ? 0xff0000ffu : 0u));
                REQUIRE(m.arena->Read<u32>(pixel + 256) == (inside ? 0xff00ff00u : 0u));
            }
        }
    }
}

TEST_CASE_METHOD(GraphicsFixture<Vulkan>, "A64 viewport swizzles use the recorded vertex source per draw") {
    constexpr u64 position_xy = 0xefd8ff800807ff00;
    constexpr std::array vertex{kSchedule, position_xy,    Mov(2, 0),      Mov(3, 1),
                                kSchedule, Position(0, 0), Position(1, 1), Position(2, 2),
                                kSchedule, Position(3, 3), kExit};
    REQUIRE(m.arena->Write(kReadStorage + 128, vertex));
    REQUIRE(m.Call("nvnProgramSetShaders", {kProgram, 2, kPairs}) == 1);
    constexpr std::array<f32, 6> triangle{-1, -1, 0, -1, -1, 1};
    REQUIRE(m.arena->Write(kStorage + 0x3000, triangle));
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 3});
    Target(kFirst);
    m.Call("nvnVertexAttribStateSetDefaults", {kBuilder});
    m.Call("nvnVertexAttribStateSetFormat", {kBuilder, 0x16, 0});
    m.Call("nvnCommandBufferBindVertexAttribState", {kCommand, 1, kBuilder});
    m.Call("nvnVertexStreamStateSetDefaults", {kBuilder});
    m.Call("nvnVertexStreamStateSetStride", {kBuilder, 8});
    m.Call("nvnCommandBufferBindVertexStreamState", {kCommand, 1, kBuilder});
    m.Call("nvnCommandBufferBindVertexBuffer", {kCommand, 0, kGpu + 0x3000, sizeof(triangle)});
    using Axes = std::array<u32, 4>;
    constexpr Axes identity{0, 2, 4, 6};
    constexpr std::array axes{identity, Axes{2, 0, 4, 6}, identity, Axes{1, 3, 4, 6}, Axes{0, 2, 4, 7}};
    for (u32 i = 0; i < axes.size(); ++i) {
        if (i) {
            REQUIRE(m.arena->Write(kBuilder, axes[i]));
            m.Call("nvnCommandBufferSetViewportSwizzles", {kCommand, 0, 1, kBuilder});
        }
        REQUIRE(m.arena->Write(kBuilder, std::array<f32, 4>{}));
        m.Call("nvnCommandBufferClearColor", {kCommand, 0, kBuilder, 15});
        m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
        m.Call("nvnCommandBufferBarrier", {kCommand, 0x12});
        REQUIRE(m.arena->Write(kBuilder, std::array<i32, 6>{0, 0, 0, 8, 6, 1}));
        m.Call("nvnCommandBufferCopyTextureToBuffer",
               {kCommand, kFirst, 0, kBuilder, kGpu + 0x8000 + 256 * i});
    }
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    m.Call("nvnProgramFinalize", {kProgram});
    m.Call("nvnMemoryPoolFinalize", {kShaders});
    REQUIRE(m.arena->Unmap(kReadStorage, 0x10000).Ok());
    Submit(list);
    REQUIRE_FALSE(m.error);
    m.Call("nvnQueueFinish", {kQueue});
    REQUIRE(m.trace.completions == 1);
    for (u32 y = 0; y < 6; ++y) {
        for (u32 x = 0; x < 8; ++x) {
            const auto pixel = kStorage + 0x8000 + 4 * (8 * y + x);
            const auto red = 0xff0000ffu;
            const auto left = (2 * x + 1) * 3 + (2 * y + 1) * 2 < 24;
            const auto swapped = (2 * y + 1) * 8 + (2 * x + 1) * 3 < 48;
            const auto mirrored = (15 - 2 * x) * 3 + (11 - 2 * y) * 2 < 24;
            CAPTURE(x, y);
            CHECK(m.arena->Read<u32>(pixel) == (left ? red : 0u));
            CHECK(m.arena->Read<u32>(pixel + 256) == (swapped ? red : 0u));
            CHECK(m.arena->Read<u32>(pixel + 512) == (left ? red : 0u));
            CHECK(m.arena->Read<u32>(pixel + 768) == (mirrored ? red : 0u));
            CHECK(m.arena->Read<u32>(pixel + 1024) == 0u);
        }
    }
}

TEST_CASE_METHOD(GraphicsFixture<Vulkan>, "A64 instances use local Maxwell IDs and base-relative streams") {
    constexpr u64 instance_id = 0xefd87f802f87ff00, to_float = 0x5cb8000000072a02;
    constexpr u64 position_xy = 0xefd8ff800807ff00, row_offset = 0xefd87f800907ff03;
    constexpr u64 add_column = 0x5c58100000270000, add_row = 0x5c58100000370101;
    constexpr std::array vertex{kSchedule,      instance_id,    to_float,  position_xy,    kSchedule,
                                row_offset,     add_column,     add_row,   kSchedule,      Mov(3, 0),
                                Mov(4, 1),      Position(0, 0), kSchedule, Position(1, 1), Position(2, 3),
                                Position(3, 4), kSchedule,      kExit};
    REQUIRE(m.arena->Write(kReadStorage + 128, vertex));
    REQUIRE(m.Call("nvnProgramSetShaders", {kProgram, 2, kPairs}) == 1);
    constexpr std::array<f32, 12> quad{-1, -1, 0, -1, -1, 0, -1, 0, 0, -1, 0, 0};
    constexpr std::array<f32, 5> rows{20, 0, 1, 1, 0};
    REQUIRE(m.arena->Write(kStorage + 0x3000, quad));
    REQUIRE(m.arena->Write(kStorage + 0x4000, rows));
    REQUIRE(m.arena->Write(kStorage + 0x5000, std::array<u16, 6>{1, 2, 3, 4, 5, 6}));
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 3});
    Target(kFirst);
    for (u64 slot : {0u, 1u}) {
        const auto attribute = kBuilder + slot * 4, stream = kBuilder + 16 + slot * 8;
        m.Call("nvnVertexAttribStateSetDefaults", {attribute});
        m.Call("nvnVertexAttribStateSetFormat", {attribute, slot ? 0x0au : 0x16u, 0});
        m.Call("nvnVertexAttribStateSetStreamIndex", {attribute, slot});
        m.Call("nvnVertexStreamStateSetDefaults", {stream});
        m.Call("nvnVertexStreamStateSetStride", {stream, slot ? 4u : 8u});
        m.Call("nvnVertexStreamStateSetDivisor", {stream, slot});
    }
    m.Call("nvnCommandBufferBindVertexAttribState", {kCommand, 2, kBuilder});
    m.Call("nvnCommandBufferBindVertexStreamState", {kCommand, 2, kBuilder + 16});
    m.Call("nvnCommandBufferBindVertexBuffer", {kCommand, 0, kGpu + 0x3000, sizeof(quad)});
    m.Call("nvnCommandBufferBindVertexBuffer", {kCommand, 1, kGpu + 0x4000, sizeof(rows)});
    m.Call("nvnCommandBufferDrawArraysInstanced", {kCommand, 4, 0, 6, 1, 2});
    SetColor(0, 1);
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 2});
    m.Call("nvnCommandBufferDrawElementsInstanced", {kCommand, 4, 1, 6, kGpu + 0x5000, ~0u, 3, 2});
    m.Call("nvnCommandBufferBarrier", {kCommand, 0x12});
    REQUIRE(m.arena->Write(kBuilder, std::array<i32, 6>{0, 0, 0, 8, 6, 1}));
    m.Call("nvnCommandBufferCopyTextureToBuffer", {kCommand, kFirst, 0, kBuilder, kGpu + 0x8000});
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    REQUIRE_FALSE(m.error);
    m.Call("nvnQueueFinish", {kQueue});
    REQUIRE(m.trace.completions == 1);
    for (u32 y = 0; y < 6; ++y) {
        for (u32 x = 0; x < 8; ++x) {
            CAPTURE(x, y);
            const auto expected = (x / 4 == y / 3) ? 0xff0000ffu : 0xff00ff00u;
            CHECK(m.arena->Read<u32>(kStorage + 0x8000 + (y * 8 + x) * 4) == expected);
        }
    }
}

TEST_CASE_METHOD(GraphicsFixture<Vulkan>,
                 "A64 feedback replays transformed positions but not the paused draw") {
    constexpr u64 position_xy = 0xefd8ff800807ff00, row_offset = 0xefd87f800907ff03;
    constexpr u64 add_row = 0x5c58100000370101;
    constexpr std::array vertex{kSchedule,      position_xy,    row_offset,     add_row,   kSchedule,
                                Mov(3, 0),      Mov(4, 1),      Position(0, 0), kSchedule, Position(1, 1),
                                Position(2, 3), Position(3, 4), kSchedule,      kExit};
    REQUIRE(m.arena->Write(kReadStorage + 128, vertex));
    REQUIRE(m.arena->Write<u8>(kControl + 0x6ec, 1));
    REQUIRE(m.arena->Write<u32>(kControl + 0x6e8, 1));
    REQUIRE(m.arena->Write<u32>(kControl + 0x6dc, 8));
    REQUIRE(m.arena->Write<u8>(kControl + 0x4dc, 2));
    REQUIRE(m.Call("nvnProgramSetShaders", {kProgram, 2, kPairs}) == 1);
    constexpr std::array<f32, 12> quad{-1, -2, -0.5, -2, -1, -1, -1, -1, -0.5, -2, -0.5, -1};
    for (u32 cell = 0; cell < 3; ++cell) {
        auto positions = quad;
        for (u32 i = 0; i < positions.size(); i += 2) {
            positions[i] += 0.5f * static_cast<f32>(cell);
        }
        REQUIRE(m.arena->Write(kStorage + 0x3000 + cell * sizeof(quad), positions));
    }
    REQUIRE(m.arena->Write<f32>(kStorage + 0x4000, 1));
    constexpr u64 output = kGpu + 0x5000, control = kGpu + 0x6000;
    constexpr std::array<u32, 5> initial{0, 16, 24, 32, 40};
    REQUIRE(m.arena->Write(kStorage + 0x6000, initial));
    REQUIRE(m.arena->Write<u32>(kStorage + 0x5000 + 96, 0xdeadbeef));
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 3});
    Target(kFirst);
    for (u64 slot : {0u, 1u}) {
        const auto attribute = kBuilder + slot * 4, stream = kBuilder + 16 + slot * 8;
        m.Call("nvnVertexAttribStateSetDefaults", {attribute});
        m.Call("nvnVertexAttribStateSetFormat", {attribute, slot ? 0x0au : 0x16u, 0});
        m.Call("nvnVertexAttribStateSetStreamIndex", {attribute, slot});
        m.Call("nvnVertexStreamStateSetDefaults", {stream});
        m.Call("nvnVertexStreamStateSetStride", {stream, slot ? 4u : 8u});
        m.Call("nvnVertexStreamStateSetDivisor", {stream, slot});
    }
    m.Call("nvnCommandBufferBindVertexAttribState", {kCommand, 2, kBuilder});
    m.Call("nvnCommandBufferBindVertexStreamState", {kCommand, 2, kBuilder + 16});
    m.Call("nvnCommandBufferBindVertexBuffer", {kCommand, 0, kGpu + 0x3000, 3 * sizeof(quad)});
    m.Call("nvnCommandBufferBindVertexBuffer", {kCommand, 1, kGpu + 0x4000, 4});
    u64 pause_control = control;
    SECTION("single binding") {
        m.Call("nvnCommandBufferBindTransformFeedbackBuffer", {kCommand, 0, output, 256});
    }
    SECTION("temporary pause retains private counters without publishing or importing them") {
        m.Call("nvnCommandBufferBindTransformFeedbackBuffer", {kCommand, 0, output, 256});
        pause_control = 0;
    }
    SECTION("plural binding copies the guest range at record time") {
        REQUIRE(m.arena->Write(kBuilder, std::array<u64, 2>{output, 256}));
        m.Call("nvnCommandBufferBindTransformFeedbackBuffers", {kCommand, 0, 1, kBuilder});
        REQUIRE(m.arena->Write<u64>(kBuilder, 0));
    }
    m.Call("nvnCommandBufferBeginTransformFeedback", {kCommand, control});
    m.Call("nvnCommandBufferCopyBufferToBuffer", {kCommand, control, control + 64, 20});
    m.Call("nvnCommandBufferDrawArraysInstanced", {kCommand, 4, 0, 6, 0, 1});
    m.Call("nvnCommandBufferPauseTransformFeedback", {kCommand, pause_control});
    m.Call("nvnCommandBufferDrawArraysInstanced", {kCommand, 4, 6, 6, 0, 1});
    m.Call("nvnCommandBufferCopyBufferToBuffer", {kCommand, control, control + 128, 20});
    m.Call("nvnCommandBufferResumeTransformFeedback", {kCommand, pause_control});
    m.Call("nvnCommandBufferDrawArraysInstanced", {kCommand, 4, 12, 6, 0, 1});
    m.Call("nvnCommandBufferEndTransformFeedback", {kCommand, control});
    m.Call("nvnCommandBufferBindVertexBuffer", {kCommand, 0, output, 96});
    m.Call("nvnCommandBufferDrawTransformFeedback", {kCommand, 4, control});
    m.Call("nvnCommandBufferBarrier", {kCommand, 0x12});
    REQUIRE(m.arena->Write(kBuilder, std::array<i32, 6>{0, 0, 0, 8, 6, 1}));
    m.Call("nvnCommandBufferCopyTextureToBuffer", {kCommand, kFirst, 0, kBuilder, kGpu + 0x8000});
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    REQUIRE_FALSE(m.error);
    m.Call("nvnQueueFinish", {kQueue});
    using Control = std::array<u32, 5>;
    CHECK(m.arena->Read<Control>(kStorage + 0x6040) == Control{8, 16, 24, 32, 40});
    const Control paused = pause_control ? Control{8, 48} : Control{8, 16, 24, 32, 40};
    CHECK(m.arena->Read<Control>(kStorage + 0x6080) == paused);
    CHECK(m.arena->Read<Control>(kStorage + 0x6000) == Control{8, 96});
    CHECK(m.arena->Read<u32>(kStorage + 0x5000 + 96) == 0xdeadbeef);
    for (u32 i = 0; i < 24; ++i) {
        CAPTURE(i);
        const auto expected = quad[i % 12] + (i % 2 || i >= 12 ? 1.f : 0.f);
        CHECK(m.arena->Read<f32>(kStorage + 0x5000 + i * 4) == expected);
    }
    for (u32 y = 0; y < 6; ++y) {
        for (u32 x = 0; x < 8; ++x) {
            CAPTURE(x, y);
            const auto covered = x < 6 && (y < 3 || x / 2 != 1);
            CHECK(m.arena->Read<u32>(kStorage + 0x8000 + (y * 8 + x) * 4) == (covered ? 0xff0000ffu : 0u));
        }
    }
}

TEST_CASE_METHOD(GraphicsFixture<Vulkan>,
                 "A64 render conditions select cells by report counts, not timestamps") {
    constexpr u64 reported = kGpu + 0x6000, equal = reported + 0x40, apart = reported + 0x80;
    REQUIRE(m.arena->Write(kStorage + 0x6040, std::array<u64, 4>{7, 1, 7, 2}));
    REQUIRE(m.arena->Write(kStorage + 0x6080, std::array<u64, 4>{7, 1, 8, 1}));
    REQUIRE(m.arena->Write(kStorage + 0x7000, std::array<u16, 6>{0, 1, 2, 1, 3, 2}));
    m.Call("nvnTextureFinalize", {kFirst});
    m.Call("nvnTextureBuilderSetDevice", {kBuilder, kDevice});
    m.Call("nvnTextureBuilderSetDefaults", {kBuilder});
    m.Call("nvnTextureBuilderSetSize2D", {kBuilder, 64, 64});
    m.Call("nvnTextureBuilderSetFormat", {kBuilder, 0x25});
    m.Call("nvnTextureBuilderSetStorage", {kBuilder, kPool, 0});
    REQUIRE(m.Call("nvnTextureInitialize", {kFirst, kBuilder}) == 1);
    const auto cell = [&](u64 index) {
        m.Call("nvnCommandBufferSetViewport", {kCommand, index % 4 * 16, index / 4 * 16, 16, 16});
        m.Call("nvnCommandBufferDrawElements", {kCommand, 4, 1, 6, kGpu + 0x7000});
    };
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 3});
    Target(kFirst);
    m.Call("nvnCommandBufferResetCounter", {kCommand, 1});
    cell(12);
    m.Call("nvnCommandBufferReportCounter", {kCommand, 1, reported});
    m.Call("nvnCommandBufferResetCounter", {kCommand, 1});
    m.Call("nvnCommandBufferReportCounter", {kCommand, 1, reported + 16});
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    REQUIRE_FALSE(m.error);
    m.Call("nvnQueueFinish", {kQueue});
    REQUIRE(m.arena->Read<u64>(kStorage + 0x6000) == 256);
    REQUIRE(m.arena->Read<u64>(kStorage + 0x6010) == 0);

    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferSetRenderEnable", {kCommand, 0});
    cell(0);
    m.Call("nvnCommandBufferSetRenderEnable", {kCommand, 1});
    cell(1);
    m.Call("nvnCommandBufferSetRenderEnableConditional", {kCommand, 0, equal});
    cell(2);
    m.Call("nvnCommandBufferSetRenderEnableConditional", {kCommand, 0, apart});
    cell(3);
    m.Call("nvnCommandBufferSetRenderEnableConditional", {kCommand, 1, apart});
    cell(4);
    m.Call("nvnCommandBufferSetRenderEnableConditional", {kCommand, 1, equal});
    cell(5);
    m.Call("nvnCommandBufferSetRenderEnableConditional", {kCommand, 1, reported});
    cell(6);
    m.Call("nvnCommandBufferSetRenderEnableConditional", {kCommand, 0, reported});
    cell(7);
    m.Call("nvnCommandBufferSetRenderEnable", {kCommand, 1});
    cell(8);
    m.Call("nvnCommandBufferReportCounter", {kCommand, 1, reported + 32});
    REQUIRE(m.arena->Write(kBuilder, std::array<i32, 6>{0, 0, 0, 64, 64, 1}));
    m.Call("nvnCommandBufferCopyTextureToBuffer", {kCommand, kFirst, 0, kBuilder, kGpu + 0x8000});
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    REQUIRE_FALSE(m.error);
    m.Call("nvnQueueFinish", {kQueue});
    CHECK(m.arena->Read<u64>(kStorage + 0x6020) == 5 * 256);
    for (u32 i = 0; i < 64 * 64; ++i) {
        const auto index = i / (64 * 16) * 4 + i % 64 / 16;
        CAPTURE(i, index);
        const bool drawn = index == 1 || index == 2 || index == 4 || index == 6 || index == 8 || index == 12;
        REQUIRE(m.arena->Read<u32>(kStorage + 0x8000 + i * 4) == (drawn ? 0xff0000ffu : 0u));
    }
}

TEST_CASE_METHOD(GraphicsFixture<Vulkan>,
                 "A64 render conditions latch once, in order with copies and reports") {
    constexpr u64 pair = kGpu + 0x6000;
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 3});
    Target(kFirst);
    m.Call("nvnCommandBufferSetRenderEnable", {kCommand, 0});
    m.Call("nvnCommandBufferCopyBufferToBuffer", {kCommand, pair + 64, pair, 8});
    m.Call("nvnCommandBufferSetRenderEnableConditional", {kCommand, 1, pair});
    m.Call("nvnCommandBufferReportValue", {kCommand, 0, pair + 4});
    m.Call("nvnCommandBufferDrawArrays", {kCommand, 4, 0, 3});
    m.Call("nvnCommandBufferSetRenderEnableConditional", {kCommand, 1, pair});
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    REQUIRE_FALSE(m.error);
    REQUIRE(m.arena->Write(kStorage + 0x6040, u64{1} << 32));
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    REQUIRE(m.arena->Write(kBuilder, std::array{0.f, 1.f, 0.f, 1.f}));
    m.Call("nvnCommandBufferClearColor", {kCommand, 0, kBuilder, 15});
    REQUIRE(m.arena->Write(kBuilder, std::array<i32, 6>{0, 0, 0, 8, 6, 1}));
    m.Call("nvnCommandBufferCopyTextureToBuffer", {kCommand, kFirst, 0, kBuilder, kGpu + 0x8000});
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    REQUIRE_FALSE(m.error);
    m.Call("nvnQueueFinish", {kQueue});
    REQUIRE(m.trace.completions == 2);
    for (u32 y = 0; y < 6; ++y) {
        for (u32 x = 0; x < 8; ++x) {
            CAPTURE(x, y);
            const bool inside = (2 * x + 1) * 6 + (2 * y + 1) * 8 < 2 * 8 * 6;
            CHECK(m.arena->Read<u32>(kStorage + 0x8000 + (y * 8 + x) * 4) == (inside ? 0xff0000ffu : 0u));
        }
    }
}

TEST_CASE_METHOD(GraphicsFixture<Vulkan>, "A64 rejects a bad condition before publishing earlier commands") {
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Run(m.Lookup("nvnCommandBufferSetRenderEnableConditional"), {kCommand, 2, kGpu});
    CHECK(m.error == Error::Unsupported);
    CHECK(m.Call("nvnCommandBufferGetCommandMemoryUsed", {kCommand}) == 0);
    m.Call("nvnCommandBufferReportValue", {kCommand, 123, kGpu + 0x6000});
    m.Call("nvnCommandBufferSetRenderEnableConditional", {kCommand, 0, kGpu + 0x1fff0});
    Submit(m.Call("nvnCommandBufferEndRecording", {kCommand}));
    CHECK(m.error == Error::Unsupported);
    m.Drain();
    CHECK(m.trace.completions == 0);
    CHECK(m.arena->Read<u32>(kStorage + 0x6000) == 0);
}

TEST_CASE_METHOD(GraphicsFixture<Vulkan>, "A64 direct indexed draws cover complementary Maxwell triangles") {
    constexpr u64 indices = 0x7000;
    REQUIRE(m.arena->Write(kStorage + indices, std::array<u16, 6>{0, 1, 2, 2, 4, 3}));
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 3});
    Target(kFirst);
    m.Call("nvnCommandBufferDrawElements", {kCommand, 4, 1, 3, kGpu + indices});
    m.Call("nvnCommandBufferDrawElementsBaseVertex", {kCommand, 4, 1, 3, kGpu + indices + 6, 0xffffffffu});
    m.Call("nvnCommandBufferBarrier", {kCommand, 0x12});
    REQUIRE(m.arena->Write(kBuilder, std::array<i32, 6>{0, 0, 0, 8, 6, 1}));
    m.Call("nvnCommandBufferCopyTextureToBuffer", {kCommand, kFirst, 0, kBuilder, kGpu + 0x8000});
    const auto handle = m.Call("nvnCommandBufferEndRecording", {kCommand});
    Submit(handle);
    REQUIRE_FALSE(m.error);
    m.Call("nvnQueueFinish", {kQueue});
    REQUIRE(m.trace.completions == 1);
    for (u32 pixel = 0; pixel < 48; ++pixel) {
        CAPTURE(pixel);
        CHECK(m.arena->Read<u32>(kStorage + 0x8000 + pixel * 4) == 0xff0000ffu);
    }
}

TEST_CASE_METHOD(GraphicsFixture<Vulkan>, "A64 indirect draws consume late arguments and earlier copies") {
    constexpr u64 indices = 0x7000, source = 0x7100, arrays = 0x7200, elements = 0x7300;
    REQUIRE(m.arena->Write(kStorage + indices, std::array<u16, 4>{0xffff, 2, 4, 3}));
    REQUIRE(m.arena->Write(kStorage + source, std::array<u32, 4>{3, 1, 0, 4}));
    REQUIRE(m.arena->Write(kStorage + arrays, std::array<u32, 4>{}));
    REQUIRE(m.arena->Write(kStorage + elements, std::array<u32, 5>{}));
    m.Call("nvnCommandBufferBeginRecording", {kCommand});
    m.Call("nvnCommandBufferBindProgram", {kCommand, kProgram, 3});
    Target(kFirst);
    m.Call("nvnCommandBufferCopyBufferToBuffer", {kCommand, kGpu + source, kGpu + arrays, 16});
    SECTION("single") {
        m.Call("nvnCommandBufferDrawArraysIndirect", {kCommand, 4, kGpu + arrays});
        m.Call("nvnCommandBufferDrawElementsIndirect", {kCommand, 4, 1, kGpu + indices, kGpu + elements});
    }
    SECTION("a previous copy changes the count from zero to one") {
        constexpr u64 count = 0x7400;
        REQUIRE(m.arena->Write(kStorage + count, 0u));
        REQUIRE(m.arena->Write(kStorage + elements + 20, std::array<u32, 5>{3, 1, ~0u, 0, 0}));
        m.Call("nvnCommandBufferCopyBufferToBuffer", {kCommand, kGpu + source + 4, kGpu + count, 4});
        m.Call("nvnCommandBufferMultiDrawArraysIndirectCount",
               {kCommand, 4, kGpu + arrays, kGpu + count, 2, 16});
        m.Call("nvnCommandBufferMultiDrawElementsIndirectCount",
               {kCommand, 4, 1, kGpu + indices, kGpu + elements, kGpu + count, 2, 20});
    }
    m.Call("nvnCommandBufferBarrier", {kCommand, 0x12});
    REQUIRE(m.arena->Write(kBuilder, std::array<i32, 6>{0, 0, 0, 8, 6, 1}));
    m.Call("nvnCommandBufferCopyTextureToBuffer", {kCommand, kFirst, 0, kBuilder, kGpu + 0x8000});
    const auto handle = m.Call("nvnCommandBufferEndRecording", {kCommand});
    Submit(handle);
    REQUIRE_FALSE(m.error);
    REQUIRE(m.arena->Write(kStorage + elements, std::array<u32, 5>{3, 1, 1, 0xffffffffu, 6}));
    m.Call("nvnQueueFinish", {kQueue});
    REQUIRE(m.trace.completions == 1);
    for (u32 pixel = 0; pixel < 48; ++pixel) {
        CAPTURE(pixel);
        CHECK(m.arena->Read<u32>(kStorage + 0x8000 + pixel * 4) == 0xff0000ffu);
    }
}

TEST_CASE("A scissored clear preserves surrounding pixels across a target switch and packed subcopies") {
    GuestMachine<Vulkan> m;
    RecordColors(m);
    m.Call("nvnQueueFinish", {kQueue});
    REQUIRE(m.trace.completions == 1);
    for (u64 y = 0; y < 4; ++y) {
        for (u64 x = 0; x < 6; ++x) {
            CAPTURE(x, y);
            const auto expected = x >= 1 && x < 4 && y >= 1 && y < 3 ? 0xff00ff00u : 0xff0000ffu;
            CHECK(m.arena->Read<u32>(kReadback + 4 * (y * 6 + x)) == expected);
        }
    }
    CHECK(m.arena->Read<u32>(kReadback + 96) == 0);
    for (u64 i = 0; i < 6; ++i) {
        CHECK(m.arena->Read<u32>(kReadback + 128 + 4 * i) == 0xffff0000u);
    }
    CHECK(m.arena->Read<u32>(kReadback + 152) == 0);
}

struct TextureDrawFixture {
    GuestMachine<Vulkan> m;
    static constexpr u64 kTextures = kPool + 0x600, kSamplers = kTextures + 32;
    static constexpr u64 kDst = kBuilder + 128, kSrc = kDst + 16;

    u64 Begin() {
        m.Initialize();
        m.Call("nvnDeviceSetWindowOriginMode", {kDevice, 1});
        m.Call("nvnMemoryPoolBuilderSetDefaults", {kBuilder});
        m.Call("nvnMemoryPoolBuilderSetDevice", {kBuilder, kDevice});
        m.Call("nvnMemoryPoolBuilderSetStorage", {kBuilder, kStorage, 0x10000});
        m.Call("nvnMemoryPoolBuilderSetFlags", {kBuilder, 0x22});
        REQUIRE(m.Call("nvnMemoryPoolInitialize", {kPool, kBuilder}) == 1);
        m.Call("nvnCommandBufferAddCommandMemory", {kCommand, kPool, 0xc000, 4096});
        m.Call("nvnTextureBuilderSetDevice", {kBuilder, kDevice});
        m.Call("nvnTextureBuilderSetDefaults", {kBuilder});
        m.Call("nvnTextureBuilderSetFormat", {kBuilder, 0x25});
        m.Call("nvnTextureBuilderSetSize2D", {kBuilder, 64, 64});
        m.Call("nvnTextureBuilderSetStorage", {kBuilder, kPool, 0});
        REQUIRE(m.Call("nvnTextureInitialize", {kFirst, kBuilder}) == 1);
        m.Call("nvnTextureBuilderSetSize2D", {kBuilder, 8, 8});
        m.Call("nvnTextureBuilderSetStorage", {kBuilder, kPool, 0x4000});
        REQUIRE(m.Call("nvnTextureInitialize", {kSecond, kBuilder}) == 1);
        REQUIRE(m.arena->Write(kBuilder, std::array<i32, 6>{0, 0, 0, 8, 8, 1}));
        m.Call("nvnTextureWriteTexels", {kSecond, 0, kBuilder, kReadStorage});
        m.Call("nvnTextureFlushTexels", {kSecond, 0, kBuilder});
        REQUIRE(m.Call("nvnTexturePoolInitialize", {kTextures, kPool, 0x5000, 32}) == 1);
        REQUIRE(m.Call("nvnSamplerPoolInitialize", {kSamplers, kPool, 0x6000, 32}) == 1);
        m.Call("nvnTexturePoolRegisterTexture", {kTextures, 7, kSecond, 0});
        m.Call("nvnSamplerBuilderSetDevice", {kBuilder, kDevice});
        m.Call("nvnSamplerBuilderSetDefaults", {kBuilder});
        m.Call("nvnSamplerBuilderSetMinMagFilter", {kBuilder, 0, 0});
        m.Call("nvnSamplerBuilderSetWrapMode", {kBuilder, 7, 7, 7});
        constexpr u64 sampler = kSamplers + 32;
        REQUIRE(m.Call("nvnSamplerInitialize", {sampler, kBuilder}) == 1);
        m.Call("nvnSamplerPoolRegisterSampler", {kSamplers, 3, sampler});
        m.Call("nvnSamplerFinalize", {sampler});
        m.Call("nvnCommandBufferBeginRecording", {kCommand});
        REQUIRE(m.arena->Write(kBuilder, kFirst));
        m.Call("nvnCommandBufferSetRenderTargets", {kCommand, 1, kBuilder});
        m.Call("nvnCommandBufferSetViewport", {kCommand, 0, 0, 64, 64});
        m.Call("nvnCommandBufferSetScissor", {kCommand, 0, 0, 64, 64});
        m.Call("nvnCommandBufferSetTexturePool", {kCommand, kTextures});
        m.Call("nvnCommandBufferSetSamplerPool", {kCommand, kSamplers});
        REQUIRE(m.arena->Write(kBuilder, std::array{32.f / 255, 64.f / 255, 96.f / 255, 1.f}));
        m.Call("nvnCommandBufferClearColor", {kCommand, 0, kBuilder, 15});
        return m.Call("nvnDeviceGetTextureHandle", {kDevice, 7, 3});
    }

    void Readback() {
        REQUIRE(m.arena->Write(kDst, std::array<f32, 8>{}));
        REQUIRE(m.arena->Write(kBuilder, std::array<i32, 6>{0, 0, 0, 64, 64, 1}));
        m.Call("nvnCommandBufferCopyTextureToBuffer", {kCommand, kFirst, 0, kBuilder, kGpu + 0x8000});
        const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
        REQUIRE(m.arena->Write(kBuilder, list));
        m.Call("nvnQueueSubmitCommands", {kQueue, 1, kBuilder});
        m.Call("nvnTexturePoolFinalize", {kTextures});
        m.Call("nvnSamplerPoolFinalize", {kSamplers});
        m.Call("nvnTextureFinalize", {kSecond});
        m.Call("nvnQueueFinish", {kQueue});
        REQUIRE(m.trace.completions == 1);
    }
};

TEST_CASE_METHOD(TextureDrawFixture, "A64 DrawTexture crops and reverses a source without a program") {
    m.Start();
    for (u32 i = 0; i < 64; ++i) {
        REQUIRE(m.arena->Write(kReadStorage + i * 4, 0xff000000u | i));
    }
    const auto handle = Begin();
    REQUIRE(m.arena->Write(kDst, std::array{8.f, 9.f, 20.f, 17.f}));
    REQUIRE(m.arena->Write(kSrc, std::array{6.f, 2.f, 2.f, 6.f}));
    m.Call("nvnCommandBufferDrawTexture", {kCommand, handle, kDst, kSrc});
    Readback();
    for (u32 y = 0; y < 64; ++y) {
        for (u32 x = 0; x < 64; ++x) {
            CAPTURE(x, y);
            u32 expected = 0xff604020;
            if (x >= 8 && x < 20 && y >= 9 && y < 17) {
                expected = 0xff000000u | ((2 + (y - 9) / 2) * 8 + 5 - (x - 8) / 3);
            }
            CHECK(m.arena->Read<u32>(kStorage + 0x8000 + (64 * y + x) * 4) == expected);
        }
    }
}

TEST_CASE_METHOD(TextureDrawFixture, "DrawTexture uses pixel rectangles independently of viewport swizzles") {
    m.Start();
    REQUIRE(m.arena->Write(kReadStorage, 0xff0000ffu));
    const auto handle = Begin();
    REQUIRE(m.arena->Write(kBuilder, std::array<u32, 4>{2, 0, 4, 6}));
    m.Call("nvnCommandBufferSetViewportSwizzles", {kCommand, 0, 1, kBuilder});
    REQUIRE(m.arena->Write(kDst, std::array{8.f, 12.f, 9.f, 13.f}));
    REQUIRE(m.arena->Write(kSrc, std::array{0.f, 0.f, 1.f, 1.f}));
    m.Call("nvnCommandBufferDrawTexture", {kCommand, handle, kDst, kSrc});
    Readback();
    CHECK(m.arena->Read<u32>(kStorage + 0x8000 + (64 * 12 + 8) * 4) == 0xff0000ffu);
    CHECK(m.arena->Read<u32>(kStorage + 0x8000 + (64 * 8 + 12) * 4) == 0xff604020u);
}

TEST_CASE_METHOD(TextureDrawFixture, "A64 render disable skips DrawTexture but preserves readback") {
    m.Start();
    for (u32 i = 0; i < 64; ++i) {
        REQUIRE(m.arena->Write(kReadStorage + i * 4, 0xff000000u | i));
    }
    const auto handle = Begin();
    REQUIRE(m.arena->Write(kDst, std::array{0.f, 0.f, 64.f, 64.f}));
    REQUIRE(m.arena->Write(kSrc, std::array{0.f, 0.f, 8.f, 8.f}));
    m.Call("nvnCommandBufferSetRenderEnable", {kCommand, 0});
    m.Call("nvnCommandBufferDrawTexture", {kCommand, handle, kDst, kSrc});
    REQUIRE(m.arena->Write(kBuilder, std::array<i32, 6>{0, 0, 0, 8, 8, 1}));
    m.Call("nvnCommandBufferCopyTextureToTexture", {kCommand, kSecond, 0, kBuilder, kFirst, 0, kBuilder});
    Readback();
    for (u32 i = 0; i < 64 * 64; ++i) {
        const auto x = i % 64, y = i / 64;
        const auto expected = x < 8 && y < 8 ? 0xff000000u | (y * 8 + x) : 0xff604020u;
        REQUIRE(m.arena->Read<u32>(kStorage + 0x8000 + i * 4) == expected);
    }
}

TEST_CASE_METHOD(TextureDrawFixture, "Unsupported DrawTexture submissions do not publish the clear") {
    m.Start();
    auto handle = Begin();
    REQUIRE(m.arena->Write(kDst, std::array{0.f, 0.f, 32.f, 32.f}));
    REQUIRE(m.arena->Write(kSrc, std::array{0.f, 0.f, 8.f, 8.f}));
    SECTION("A missing texture slot cannot use the zero view") {
        handle = m.Call("nvnDeviceGetTextureHandle", {kDevice, 8, 3});
    }
    SECTION("A linear sampler cannot become a nearest blit") {
        m.Call("nvnSamplerBuilderSetDevice", {kBuilder, kDevice});
        m.Call("nvnSamplerBuilderSetDefaults", {kBuilder});
        m.Call("nvnSamplerBuilderSetMinMagFilter", {kBuilder, 1, 1});
        m.Call("nvnSamplerBuilderSetWrapMode", {kBuilder, 7, 7, 7});
        m.Call("nvnSamplerPoolRegisterSamplerBuilder", {kSamplers, 4, kBuilder});
        handle = m.Call("nvnDeviceGetTextureHandle", {kDevice, 7, 4});
    }
    SECTION("A partial channel mask cannot overwrite every channel") {
        m.Call("nvnChannelMaskStateSetDefaults", {kBuilder});
        m.Call("nvnChannelMaskStateSetChannelMask", {kBuilder, 0, 1, 0, 0, 1});
        m.Call("nvnCommandBufferBindChannelMaskState", {kCommand, kBuilder});
    }
    SECTION("A fractional source cannot round to another texel") {
        REQUIRE(m.arena->Write(kSrc, std::array{0.5f, 0.f, 8.f, 8.f}));
    }
    SECTION("The blit cannot bypass a scissor") {
        m.Call("nvnCommandBufferSetScissor", {kCommand, 1, 0, 63, 64});
    }
    SECTION("The blit cannot bypass an alpha test") {
        m.Call("nvnColorStateSetDefaults", {kBuilder});
        m.Call("nvnColorStateSetAlphaTest", {kBuilder, 5});
        m.Call("nvnCommandBufferBindColorState", {kCommand, kBuilder});
    }
    SECTION("The blit cannot write a masked-out sample") {
        m.Call("nvnCommandBufferSetSampleMask", {kCommand, 0xfffffffe});
    }
    SECTION("The blit cannot bypass rasterizer discard") {
        m.Call("nvnCommandBufferSetRasterizerDiscard", {kCommand, 1});
    }
    SECTION("An out-of-range coordinate cannot wrap") {
        REQUIRE(m.arena->Write(kDst, std::array{0.f, 0.f, 0x1p32f, 32.f}));
    }
    m.Call("nvnCommandBufferDrawTexture", {kCommand, handle, kDst, kSrc});
    const auto list = m.Call("nvnCommandBufferEndRecording", {kCommand});
    REQUIRE(m.arena->Write(kBuilder, list));
    m.Run(m.Lookup("nvnQueueSubmitCommands"), {kQueue, 1, kBuilder});
    REQUIRE(m.error);
    m.Drain();
    CHECK(m.trace.completions == 0);
    CHECK(m.arena->Read<u32>(kStorage) == 0u);
}

TEST_CASE_METHOD(TextureDrawFixture, "Amberlith's isolated DrawTexture matches its pixel oracle",
                 "[.amberlith]") {
    constexpr u64 image = 0x400000, path = kCommand - 0x61b0;
    std::ifstream file("amberlith.nro", std::ios::binary);
    std::vector<u8> code(0x1fd000);
    REQUIRE(file.read(reinterpret_cast<char*>(code.data()), static_cast<std::streamsize>(code.size())));
    REQUIRE(m.arena);
    REQUIRE(m.arena->Map(image, 0x200000, T::Code, P::ReadExecute, code).Ok());
    m.Start(cpu::CodeImage{image, code.size(), {}});
    for (u32 i = 0; i < 64; ++i) {
        m.Run(image + 0x46c80, {i % 8, i / 8, kReadStorage + i * 4});
        REQUIRE_FALSE(m.error);
    }
    const auto handle = Begin();
    REQUIRE(m.arena->Write(path + 0x1120, m.Lookup("nvnCommandBufferDrawTexture")));
    REQUIRE(m.arena->Write(path + 0x76d0, handle));
    REQUIRE(m.arena->Write(path + 0x7710, 1u));
    REQUIRE(m.arena->Write(kDst, std::array{0.f, 0.f, 32.f, 32.f}));
    REQUIRE(m.arena->Write(kSrc, std::array{0.f, 0.f, 8.f, 8.f}));
    m.calls.clear();
    m.Run(image + 0x16280, {path, 0, kDst, kSrc});
    REQUIRE(m.calls == std::vector{Function::CommandBufferDrawTexture});
    REQUIRE_FALSE(m.error);
    Readback();
    for (u32 y = 0; y < 64; ++y) {
        for (u32 x = 0; x < 64; ++x) {
            CAPTURE(x, y);
            u32 expected = 0xff604020;
            if (x < 32 && y < 32) {
                m.Run(image + 0xf9ae0, {x, y, kBuilder});
                REQUIRE_FALSE(m.error);
                expected = *m.arena->Read<u32>(kBuilder);
            }
            CHECK(m.arena->Read<u32>(kStorage + 0x8000 + (64 * y + x) * 4) == expected);
        }
    }
}

} // namespace lichii::gpu::nvn::test
