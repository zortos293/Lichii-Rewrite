// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Amberlith contributors
#include "gpu/nvn/guest/machine.test.hpp"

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
        mapping = std::make_shared<Lease>(*arena, *renderer, pool.description.storage);
        renderer->Map(pool.id, pool.description.storage);
        if (renderer->Failure()) {
            return {};
        }
        return Pinned<u64>{kGpu + (static_cast<u64>(pool.id) - 1) * 0x10000, std::move(mapping)};
    }
    std::optional<Pinned<UploadSpace>> ReserveUpload(u64) override { return {}; }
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

} // namespace lichii::gpu::nvn::test
