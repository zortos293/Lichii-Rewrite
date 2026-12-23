#include <catch2/catch_test_macros.hpp>

#include "host/window/window.hpp"

namespace lichii::host {

TEST_CASE("Headless needs no display and tolerates repeated detach") {
    Window window([](WindowEvent) { FAIL("Unexpected event"); });
    REQUIRE(window.SetSurface({}));
    REQUIRE(window.SetSurface({LX_SURFACE_NONE, 1280, 720, 1, 0}));
    window.LoseSurface();
    window.Poll();
    REQUIRE(std::holds_alternative<std::monostate>(window.Native()));
    REQUIRE_FALSE(window.State().display.refresh_hz);
    REQUIRE_FALSE(window.State().display.hdr_capable);
    REQUIRE_FALSE(window.State().display.vrr_capable);
    REQUIRE_FALSE(window.SetFullscreen(true));
}

TEST_CASE("Reject unusable surface descriptors before opening a display") {
    Window window;
    for (const LxSurface surface :
         {LxSurface{LX_SURFACE_X11, 1, 1, 1, 0}, LxSurface{LX_SURFACE_WIN32, 1, 1, 0, 1},
          LxSurface{LX_SURFACE_ANDROID, 0, 1, 1, 1}, LxSurface{LX_SURFACE_OWN_WINDOW, UINT32_MAX, 1, 1, 0}}) {
        REQUIRE(window.SetSurface(surface) == std::unexpected(WindowError::InvalidSurface));
    }
    REQUIRE(window.SetSurface({LX_SURFACE_SHARED_IMAGES, 1, 1, 1, 1}) ==
            std::unexpected(WindowError::Unsupported));
}

} // namespace lichii::host
