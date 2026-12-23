#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <png.h>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <vector>
#include <wayland-client.h>

#include "host/window/window.hpp"

namespace lichii::host {
namespace {

void PollUntil(Window& window, const auto& done) {
    using namespace std::chrono_literals;
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (!done() && std::chrono::steady_clock::now() < end) {
        window.Poll();
        std::this_thread::sleep_for(1ms);
    }
    REQUIRE(done());
}

constexpr u32 Pixel(u32 x, u32 y, u32 width, u32 height) {
    return 0xff000064u | (x < width / 2 ? 0xff0000u : 0u) | (y < height / 2 ? 0xff00u : 0u);
}

void Present(Window& window) {
    const auto [display, surface] = std::get<WaylandSurface>(window.Native());
    wl_shm* shm{};
    auto* registry = wl_display_get_registry(display);
    static constexpr wl_registry_listener listener{
        .global =
            [](void* data, wl_registry* globals, u32 id, const char* name, u32) {
                if (std::string_view(name) == wl_shm_interface.name) {
                    *static_cast<wl_shm**>(data) =
                        static_cast<wl_shm*>(wl_registry_bind(globals, id, &wl_shm_interface, 1));
                }
            },
        .global_remove = [](void*, wl_registry*, u32) {},
    };
    wl_registry_add_listener(registry, &listener, &shm);
    REQUIRE(wl_display_roundtrip(display) >= 0);
    REQUIRE(shm);
    const auto width = window.State().width;
    const auto height = window.State().height;
    std::vector<u32> pixels(width * height);
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            pixels[y * width + x] = Pixel(x, y, width, height);
        }
    }
    const auto file = std::unique_ptr<FILE, decltype(&std::fclose)>(std::tmpfile(), std::fclose);
    REQUIRE(file);
    REQUIRE(std::fwrite(pixels.data(), sizeof(u32), pixels.size(), file.get()) == pixels.size());
    REQUIRE(std::fflush(file.get()) == 0);
    auto* pool = wl_shm_create_pool(shm, fileno(file.get()), static_cast<i32>(pixels.size() * sizeof(u32)));
    auto* buffer = wl_shm_pool_create_buffer(pool, 0, static_cast<i32>(width), static_cast<i32>(height),
                                             static_cast<i32>(width * 4), WL_SHM_FORMAT_XRGB8888);
    bool shown{};
    static constexpr wl_callback_listener frame{
        .done = [](void* data, wl_callback*, u32) { *static_cast<bool*>(data) = true; },
    };
    auto* callback = wl_surface_frame(surface);
    wl_callback_add_listener(callback, &frame, &shown);
    wl_surface_attach(surface, buffer, 0, 0);
    wl_surface_damage(surface, 0, 0, INT32_MAX, INT32_MAX);
    wl_surface_commit(surface);
    PollUntil(window, [&] { return shown; });
    wl_callback_destroy(callback);
    wl_buffer_destroy(buffer);
    wl_shm_pool_destroy(pool);
    wl_shm_destroy(shm);
    wl_registry_destroy(registry);
}

void CheckScreenshot(const WindowState& state) {
    REQUIRE(std::system("weston-screenshooter") == 0);
    for (const auto& file : std::filesystem::directory_iterator(".")) {
        if (file.path().extension() != ".png") {
            continue;
        }
        png_image image{};
        image.version = PNG_IMAGE_VERSION;
        REQUIRE(png_image_begin_read_from_file(&image, file.path().c_str()));
        REQUIRE(image.width == state.width);
        REQUIRE(image.height == state.height);
        image.format = PNG_FORMAT_BGRA;
        std::vector<u32> pixels(image.width * image.height);
        REQUIRE(png_image_finish_read(&image, nullptr, pixels.data(), 0, nullptr));
        png_image_free(&image);
        for (u32 y = 0; y < state.height; ++y) {
            for (u32 x = 0; x < state.width; ++x) {
                const auto actual = pixels[y * state.width + x];
                if (actual != Pixel(x, y, state.width, state.height)) {
                    FAIL("Wrong pixel at " << x << ", " << y << ": " << std::hex << actual);
                }
            }
        }
        return;
    }
    FAIL("Weston did not save a screenshot");
}

TEST_CASE("Weston displays the game pattern and reports scale, fullscreen and display loss") {
    std::vector<WindowEvent> events;
    Window window([&](WindowEvent event) { events.push_back(event); });
    REQUIRE(window.SetSurface({LX_SURFACE_OWN_WINDOW, 160, 120, 1, 0}));
    REQUIRE(events == std::vector{WindowEvent::SurfaceReplaced});
    REQUIRE(window.SetFullscreen(true));
    PollUntil(window, [&] { return window.State().fullscreen; });
    REQUIRE(std::ranges::contains(events, WindowEvent::FullscreenChanged));
    REQUIRE(std::ranges::contains(events, WindowEvent::Resized));
    Present(window);
    PollUntil(window, [&] { return window.State().scale == 2; });
    REQUIRE(std::ranges::contains(events, WindowEvent::ScaleChanged));
    REQUIRE(window.State().display.refresh_hz.value_or(0) > 0);
    REQUIRE(std::ranges::contains(events, WindowEvent::DisplayChanged));
    Present(window);
    CheckScreenshot(window.State());
    REQUIRE(window.SetFullscreen(false));
    PollUntil(window, [&] { return !window.State().fullscreen; });
    std::ofstream("disconnect").close();
    PollUntil(window, [&] { return events.back() == WindowEvent::SurfaceLost; });
    REQUIRE(std::holds_alternative<std::monostate>(window.Native()));
}

} // namespace
} // namespace lichii::host
