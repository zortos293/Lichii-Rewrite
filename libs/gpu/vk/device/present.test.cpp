#include "gpu/vk/device/device.hpp"

#include <catch2/catch_test_macros.hpp>
#include <xcb/xcb.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <thread>

namespace lichii::gpu::vk {
namespace {

using namespace std::chrono_literals;

void VerifyScreen(xcb_connection_t* connection, xcb_window_t root, VkExtent2D pixels, u32 expected) {
    const auto end = std::chrono::steady_clock::now() + 2s;
    u32 actual{};
    do {
        const auto cookie =
            xcb_get_image(connection, XCB_IMAGE_FORMAT_Z_PIXMAP, root, 20, 20, static_cast<u16>(pixels.width),
                          static_cast<u16>(pixels.height), 0xffffff);
        const std::unique_ptr<xcb_get_image_reply_t, decltype(&std::free)> image{
            xcb_get_image_reply(connection, cookie, nullptr), std::free};
        REQUIRE(image);
        const u32 size = pixels.width * pixels.height;
        REQUIRE(xcb_get_image_data_length(image.get()) == static_cast<int>(4 * size));
        u32 i{};
        for (; i < size; ++i) {
            std::memcpy(&actual, xcb_get_image_data(image.get()) + i * 4, 4);
            if ((actual & 0xffffff) != expected) {
                break;
            }
        }
        if (i == size) {
            return;
        }
        std::this_thread::sleep_for(5ms);
    } while (std::chrono::steady_clock::now() < end);
    FAIL("Screen pixel 0x" << std::hex << actual << " expected 0x" << expected);
}

TEST_CASE("Lavapipe clears reach the X screen before and after a resize") {
    std::unique_ptr<xcb_connection_t, decltype(&xcb_disconnect)> display{xcb_connect(nullptr, nullptr),
                                                                         xcb_disconnect};
    auto* connection = display.get();
    REQUIRE_FALSE(xcb_connection_has_error(connection));
    const auto root = xcb_setup_roots_iterator(xcb_get_setup(connection)).data->root;
    const auto window = xcb_generate_id(connection);
    VkExtent2D pixels{160, 120};
    xcb_create_window(connection, XCB_COPY_FROM_PARENT, window, root, 20, 20, 160, 120, 0,
                      XCB_WINDOW_CLASS_INPUT_OUTPUT, XCB_COPY_FROM_PARENT, 0, nullptr);
    REQUIRE_FALSE(xcb_request_check(connection, xcb_map_window_checked(connection, window)));
    const auto opened = Device::Open(host::XcbSurface{connection, window});
    if (!opened) {
        FAIL(opened.error().operation << " failed: " << opened.error().result);
    }
    auto& device = **opened;
    REQUIRE(device.Caps().MeetsFloor());
    REQUIRE(device.Caps().driver.driverID == VK_DRIVER_ID_MESA_LLVMPIPE);
    REQUIRE(device.Policy().Applies("maxPushConstantsSize"));
    auto clear = [&](VkClearColorValue color, u32 expected) {
        for (int attempt = 0; attempt < 4; ++attempt) {
            const auto result = device.PresentClear(pixels, color);
            if (!result) {
                FAIL(result.error().operation << " failed: " << result.error().result);
            }
            if (*result == Presentation::Presented) {
                REQUIRE(device.Extent().width == pixels.width);
                REQUIRE(device.Extent().height == pixels.height);
                VerifyScreen(connection, root, pixels, expected);
                return;
            }
            REQUIRE(*result == Presentation::Retry);
        }
        FAIL("Swapchain did not recover");
    };
    for (int i = 0; i < 5; ++i) {
        clear({.float32 = {1, 0, 0, 1}}, 0xff0000);
        clear({.float32 = {0, 1, 0, 1}}, 0x00ff00);
    }
    pixels = {227, 143};
    const u32 size[]{pixels.width, pixels.height};
    REQUIRE_FALSE(xcb_request_check(
        connection, xcb_configure_window_checked(connection, window,
                                                 XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, size)));
    clear({.float32 = {0, 0, 1, 1}}, 0x0000ff);
    const auto paused = device.PresentClear({0, 0}, {});
    REQUIRE(paused);
    REQUIRE(*paused == Presentation::Suspended);
    clear({.float32 = {1, 0, 1, 1}}, 0xff00ff);
}

} // namespace
} // namespace lichii::gpu::vk
