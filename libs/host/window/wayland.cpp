#include "host/window/backend.hpp"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <poll.h>
#include <span>
#include <string_view>
#include <vector>
#include <wayland-client.h>
#include <xdg-shell-client-protocol.h>

namespace lichii::host {
namespace {

struct Output {
    u32 name;
    wl_output* output;
    bool entered{};
    i32 scale{1};
    i32 refresh{};

    ~Output() { wl_output_destroy(output); }
};

struct Configure {
    i32 width;
    i32 height;
    bool focused;
    bool fullscreen;
    bool maximized;
};

constexpr wl_output_listener kOutputListener{
    .geometry = [](void*, wl_output*, i32, i32, i32, i32, i32, const char*, const char*, i32) {},
    .mode =
        [](void* data, wl_output*, u32 flags, i32, i32, i32 refresh) {
            if (flags & WL_OUTPUT_MODE_CURRENT) {
                static_cast<Output*>(data)->refresh = refresh;
            }
        },
    .done = [](void*, wl_output*) {},
    .scale = [](void* data, wl_output*, i32 scale) { static_cast<Output*>(data)->scale = scale; },
    .name = nullptr,
    .description = nullptr,
};

class WaylandWindow final : public WindowBackend {
public:
    ~WaylandWindow() override {
        if (toplevel_) {
            xdg_toplevel_destroy(toplevel_);
        }
        if (xdg_surface_) {
            xdg_surface_destroy(xdg_surface_);
        }
        if (surface_) {
            wl_surface_destroy(surface_);
        }
        if (shell_) {
            xdg_wm_base_destroy(shell_);
        }
        if (compositor_) {
            wl_compositor_destroy(compositor_);
        }
        outputs_.clear();
        if (registry_) {
            wl_registry_destroy(registry_);
        }
        if (display_) {
            wl_display_disconnect(display_);
        }
    }

    bool Create(const LxSurface& surface) {
        static constexpr wl_registry_listener kRegistry{
            .global = [](void* data, wl_registry*, u32 name, const char* interface,
                         u32 version) { static_cast<WaylandWindow*>(data)->Bind(name, interface, version); },
            .global_remove =
                [](void* data, wl_registry*, u32 name) {
                    std::erase_if(static_cast<WaylandWindow*>(data)->outputs_,
                                  [name](const auto& item) { return item->name == name; });
                },
        };
        static constexpr wl_surface_listener kSurface{
            .enter = [](void* data, wl_surface*,
                        wl_output* output) { static_cast<WaylandWindow*>(data)->Enter(output, true); },
            .leave = [](void* data, wl_surface*,
                        wl_output* output) { static_cast<WaylandWindow*>(data)->Enter(output, false); },
            .preferred_buffer_scale = nullptr,
            .preferred_buffer_transform = nullptr,
        };
        static constexpr xdg_surface_listener kConfigure{
            .configure =
                [](void* data, xdg_surface* surface, u32 serial) {
                    xdg_surface_ack_configure(surface, serial);
                    static_cast<WaylandWindow*>(data)->ApplyConfigure();
                },
        };
        static constexpr xdg_toplevel_listener kToplevel{
            .configure =
                [](void* data, xdg_toplevel*, i32 width, i32 height, wl_array* states) {
                    auto& self = *static_cast<WaylandWindow*>(data);
                    const std::span flags(static_cast<u32*>(states->data), states->size / sizeof(u32));
                    self.pending_ =
                        Configure{width, height, std::ranges::contains(flags, XDG_TOPLEVEL_STATE_ACTIVATED),
                                  std::ranges::contains(flags, XDG_TOPLEVEL_STATE_FULLSCREEN),
                                  std::ranges::contains(flags, XDG_TOPLEVEL_STATE_MAXIMIZED)};
                },
            .close = [](void* data,
                        xdg_toplevel*) { static_cast<WaylandWindow*>(data)->close_requested = true; },
            .configure_bounds = nullptr,
            .wm_capabilities = nullptr,
        };

        display_ = wl_display_connect(nullptr);
        if (!display_) {
            return false;
        }
        registry_ = wl_display_get_registry(display_);
        if (!registry_ || wl_registry_add_listener(registry_, &kRegistry, this) < 0 ||
            wl_display_roundtrip(display_) < 0 || !compositor_ || !shell_) {
            return false;
        }
        surface_ = wl_compositor_create_surface(compositor_);
        if (!surface_ || wl_surface_add_listener(surface_, &kSurface, this) < 0) {
            return false;
        }
        xdg_surface_ = xdg_wm_base_get_xdg_surface(shell_, surface_);
        if (!xdg_surface_ || xdg_surface_add_listener(xdg_surface_, &kConfigure, this) < 0) {
            return false;
        }
        toplevel_ = xdg_surface_get_toplevel(xdg_surface_);
        if (!toplevel_ || xdg_toplevel_add_listener(toplevel_, &kToplevel, this) < 0) {
            return false;
        }
        xdg_toplevel_set_title(toplevel_, "Lichii");
        xdg_toplevel_set_app_id(toplevel_, "lichii");
        native = WaylandSurface{display_, surface_};
        scale_ = static_cast<u32>(std::clamp(std::round(static_cast<f64>(surface.scale)), 1.0,
                                             static_cast<f64>(std::min(surface.width, surface.height))));
        wl_surface_set_buffer_scale(surface_, static_cast<i32>(scale_));
        Resize(surface);
        wl_surface_commit(surface_);
        while (!configured_) {
            if (wl_display_dispatch(display_) < 0) {
                return false;
            }
        }
        UpdateOutput();
        return wl_display_flush(display_) >= 0 || errno == EAGAIN;
    }

    WindowResult Resize(const LxSurface& surface) override {
        if (state.fullscreen) {
            return std::unexpected(WindowError::Unavailable);
        }
        windowed_width_ = std::max(1u, surface.width / scale_);
        windowed_height_ = std::max(1u, surface.height / scale_);
        width_ = windowed_width_;
        height_ = windowed_height_;
        UpdateOutput();
        return {};
    }

    WindowResult SetFullscreen(bool fullscreen) override {
        if (fullscreen) {
            xdg_toplevel_set_fullscreen(toplevel_, nullptr);
        } else {
            xdg_toplevel_unset_fullscreen(toplevel_);
        }
        if (wl_display_flush(display_) < 0 && errno != EAGAIN) {
            return std::unexpected(WindowError::Unavailable);
        }
        return {};
    }

    void Poll() override {
        while (wl_display_prepare_read(display_) != 0) {
            if (wl_display_dispatch_pending(display_) < 0) {
                lost = true;
                return;
            }
        }
        pollfd fd{wl_display_get_fd(display_), POLLIN, 0};
        const int ready = poll(&fd, 1, 0);
        if (ready > 0) {
            lost = wl_display_read_events(display_) < 0 || wl_display_dispatch_pending(display_) < 0;
        } else {
            wl_display_cancel_read(display_);
            lost = ready < 0 && errno != EINTR;
        }
        if (!lost) {
            UpdateOutput();
            lost = wl_display_flush(display_) < 0 && errno != EAGAIN;
        }
    }

private:
    void ApplyConfigure() {
        configured_ = true;
        if (!pending_) {
            return;
        }
        const auto [width, height, focused, fullscreen, maximized] = *pending_;
        pending_.reset();
        state.focused = focused;
        state.fullscreen = fullscreen;
        width_ = width > 0 ? static_cast<u32>(width) : windowed_width_;
        height_ = height > 0 ? static_cast<u32>(height) : windowed_height_;
        if (!fullscreen && !maximized) {
            windowed_width_ = width_;
            windowed_height_ = height_;
        }
    }

    void UpdateOutput() {
        const Output* selected = nullptr;
        for (const auto& output : outputs_) {
            if (output->entered && (!selected || output->scale > selected->scale)) {
                selected = output.get();
            }
        }
        state.display = {};
        if (selected) {
            if (selected->refresh > 0) {
                state.display.refresh_hz = selected->refresh / 1000.0;
            }
            if (selected->scale > 0 && static_cast<u32>(selected->scale) != scale_) {
                scale_ = static_cast<u32>(selected->scale);
                wl_surface_set_buffer_scale(surface_, selected->scale);
            }
        }
        state.scale = static_cast<f32>(scale_);
        state.width = width_ * scale_;
        state.height = height_ * scale_;
    }

    void Enter(wl_output* output, bool entered) {
        for (auto& item : outputs_) {
            if (item->output == output) {
                item->entered = entered;
            }
        }
    }

    void Bind(u32 name, std::string_view interface, u32 version) {
        if (interface == wl_compositor_interface.name && version >= 3) {
            compositor_ =
                static_cast<wl_compositor*>(wl_registry_bind(registry_, name, &wl_compositor_interface, 3));
        } else if (interface == xdg_wm_base_interface.name) {
            static constexpr xdg_wm_base_listener kShell{
                .ping = [](void*, xdg_wm_base* shell, u32 serial) { xdg_wm_base_pong(shell, serial); },
            };
            shell_ = static_cast<xdg_wm_base*>(wl_registry_bind(registry_, name, &xdg_wm_base_interface, 1));
            if (shell_) {
                xdg_wm_base_add_listener(shell_, &kShell, this);
            }
        } else if (interface == wl_output_interface.name) {
            auto output = std::make_unique<Output>();
            output->name = name;
            output->output = static_cast<wl_output*>(
                wl_registry_bind(registry_, name, &wl_output_interface, std::min(version, 2u)));
            wl_output_add_listener(output->output, &kOutputListener, output.get());
            outputs_.push_back(std::move(output));
        }
    }

    wl_display* display_{};
    wl_registry* registry_{};
    wl_compositor* compositor_{};
    xdg_wm_base* shell_{};
    wl_surface* surface_{};
    xdg_surface* xdg_surface_{};
    xdg_toplevel* toplevel_{};
    std::vector<std::unique_ptr<Output>> outputs_;
    std::optional<Configure> pending_;
    u32 scale_{1};
    u32 width_{};
    u32 height_{};
    u32 windowed_width_{};
    u32 windowed_height_{};
    bool configured_{};
};

} // namespace

OpenResult OpenWayland(const LxSurface& surface) {
    auto window = std::make_unique<WaylandWindow>();
    if (!window->Create(surface)) {
        return std::unexpected(WindowError::Unavailable);
    }
    return window;
}

} // namespace lichii::host
