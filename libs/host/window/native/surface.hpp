#pragma once

#include <variant>

#include "base/types.hpp"

struct ANativeWindow;
struct wl_display;
struct wl_surface;
struct xcb_connection_t;

namespace lichii::host {

struct XcbSurface {
    xcb_connection_t* connection;
    u32 window;
};

struct WaylandSurface {
    wl_display* display;
    wl_surface* surface;
};

struct Win32Surface {
    void* instance;
    void* window;
};

struct AndroidSurface {
    ANativeWindow* window;
};

using NativeSurface = std::variant<std::monostate, XcbSurface, WaylandSurface, Win32Surface, AndroidSurface>;

} // namespace lichii::host
