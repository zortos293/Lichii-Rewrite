#include <chrono>
#include <cstdlib>
#include <fstream>
#include <thread>

#include <catch2/catch_test_macros.hpp>
#include <xcb/xcb.h>

#include "os/service/family.hpp"
#include "session/core/guest.hpp"

namespace lichii::session {
namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
constexpr u32 kWidth = 96, kHeight = 48;

struct Screen {
    std::unique_ptr<xcb_connection_t, decltype(&xcb_disconnect)> connection{xcb_connect(nullptr, nullptr),
                                                                            xcb_disconnect};
    xcb_window_t root{}, parent{};
    Screen() {
        auto* x = connection.get();
        REQUIRE_FALSE(xcb_connection_has_error(x));
        root = xcb_setup_roots_iterator(xcb_get_setup(x)).data->root;
        parent = xcb_generate_id(x);
        xcb_create_window(x, XCB_COPY_FROM_PARENT, parent, root, 0, 0, kWidth, kHeight, 0,
                          XCB_WINDOW_CLASS_INPUT_OUTPUT, XCB_COPY_FROM_PARENT, 0, nullptr);
        REQUIRE_FALSE(xcb_request_check(x, xcb_map_window_checked(x, parent)));
    }

    bool Red() const {
        auto* x = connection.get();
        auto cookie = xcb_get_image(x, XCB_IMAGE_FORMAT_Z_PIXMAP, root, 0, 0, kWidth, kHeight, 0xffffff);
        std::unique_ptr<xcb_get_image_reply_t, decltype(&std::free)> image{
            xcb_get_image_reply(x, cookie, nullptr), std::free};
        REQUIRE(image);
        REQUIRE(xcb_get_image_data_length(image.get()) == 4 * kWidth * kHeight);
        for (u32 i = 0; i < kWidth * kHeight; ++i) {
            u32 pixel{};
            std::memcpy(&pixel, xcb_get_image_data(image.get()) + i * 4, 4);
            if ((pixel & 0xffffff) != 0xff0000) {
                return false;
            }
        }
        return true;
    }
};

std::optional<Fatal> Run(u8 mode, Screen* screen, WindowPolicy policy = WindowPolicy::Optional) {
    std::ifstream input{"window.nro", std::ios::binary};
    std::string bytes{std::istreambuf_iterator<char>{input}, {}};
    REQUIRE(bytes.size() == 0x40000);
    bytes[0x1fffc] = static_cast<char>(mode);
    std::ofstream{"display.nro", std::ios::binary} << bytes;
    auto services = std::make_shared<os::service::ServiceRegistry>();
    os::service::InstallFamilies(*services);
    Guest guest{screen ? LxSurface{LX_SURFACE_X11, kWidth, kHeight, 1, screen->parent} : LxSurface{}, policy};
    REQUIRE_FALSE(guest.Start({"display.nro", 0, {}}, services));
    if (mode == 4 || mode == 5) {
        const auto deadline = Clock::now() + 10s;
        while (mode == 4 && !screen->Red()) {
            REQUIRE(Clock::now() < deadline);
            std::this_thread::sleep_for(5ms);
        }
        REQUIRE_FALSE(guest.WaitUntil(Clock::now() + 50ms));
        auto* x = screen->connection.get();
        REQUIRE_FALSE(xcb_request_check(x, xcb_destroy_window_checked(x, screen->parent)));
        REQUIRE(guest.WaitUntil(Clock::now() + 2s));
    }
    REQUIRE(guest.WaitUntil(Clock::now() + 15s));
    bool red = false;
    if (screen && !mode) {
        const auto deadline = Clock::now() + 1s;
        while (!(red = screen->Red()) && Clock::now() < deadline) {
            std::this_thread::sleep_for(5ms);
        }
    }
    auto failure = guest.Join();
    if (mode == 4 || mode == 5) {
        const u64 expected = mode == 4 ? 3 : 0;
        CHECK(guest.PresentedFrames() == expected);
        CHECK(guest.Join() == failure);
        CHECK(guest.PresentedFrames() == expected);
        REQUIRE(guest.Start({}, services));
        CHECK(guest.PresentedFrames() == 0);
    }
    if (screen && !mode && !failure) {
        CHECK(red);
    }
    return failure;
}

TEST_CASE("A64 opens VI, waits for refresh, rotates textures and presents again after reopening") {
    Screen screen;
    REQUIRE_FALSE(screen.Red());
    const auto fatal = Run(0, &screen);
    INFO((fatal ? fatal->message + ": " + fatal->details : ""));
    REQUIRE_FALSE(fatal);
}

TEST_CASE("A reopened VI layer cannot satisfy an old NVN acquisition") {
    Screen screen;
    const auto fatal = Run(1, &screen);
    REQUIRE(fatal);
    CHECK(fatal->details.contains("nvnWindowAcquireTexture"));
}

TEST_CASE("Losing the X11 parent stops a guest waiting for refresh without further NVN calls") {
    Screen screen;
    REQUIRE_FALSE(Run(4, &screen));
}

TEST_CASE("An interrupted windowed run cannot report a normal guest exit") {
    Screen screen;
    const auto fatal = Run(4, &screen, WindowPolicy::RequireIfRequested);
    REQUIRE(fatal);
    CHECK(fatal->kind == FatalKind::EmulatorError);
    CHECK(fatal->message.contains("window closed"));
}

TEST_CASE("Parent loss interrupts VI refresh waits before the first NVN call") {
    Screen screen;
    REQUIRE_FALSE(Run(5, &screen));
}

TEST_CASE("Neither the VI parcel nor a headless device supplies a native window") {
    Screen screen;
    for (auto* target : {&screen, static_cast<Screen*>(nullptr)}) {
        const auto fatal = Run(target ? 2 : 3, target);
        REQUIRE(fatal);
        CHECK(fatal->details.contains("nvnWindowInitialize"));
    }
}

} // namespace
} // namespace lichii::session
