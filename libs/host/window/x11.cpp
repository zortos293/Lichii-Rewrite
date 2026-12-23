#include "host/window/backend.hpp"

#include <algorithm>
#include <cstdlib>
#include <span>
#include <string_view>
#include <vector>
#include <xcb/randr.h>
#include <xcb/xcb.h>

namespace lichii::host {
namespace {

template <class T>
auto Reply(T* reply) {
    return std::unique_ptr<T, decltype(&std::free)>(reply, std::free);
}

class X11Window final : public WindowBackend {
public:
    ~X11Window() override {
        if (connection_) {
            xcb_disconnect(connection_);
        }
    }

    WindowResult Create(const LxSurface& surface) {
        if (surface.handle > UINT32_MAX || surface.width > UINT16_MAX || surface.height > UINT16_MAX) {
            return std::unexpected(WindowError::InvalidSurface);
        }
        int screen = 0;
        connection_ = xcb_connect(nullptr, &screen);
        if (xcb_connection_has_error(connection_)) {
            return std::unexpected(WindowError::Unavailable);
        }
        wm_state_ = Atom("_NET_WM_STATE");
        fullscreen_ = Atom("_NET_WM_STATE_FULLSCREEN");
        window_ = xcb_generate_id(connection_);
        u32 background = 0;
        if (surface.kind == LX_SURFACE_X11) {
            parent_ = static_cast<xcb_window_t>(surface.handle);
            const auto geometry =
                Reply(xcb_get_geometry_reply(connection_, xcb_get_geometry(connection_, parent_), nullptr));
            if (!geometry) {
                return std::unexpected(WindowError::InvalidSurface);
            }
            root_ = geometry->root;
            parent_width_ = geometry->width;
            parent_height_ = geometry->height;
            background = geometry->depth == 32 ? 0xff000000u : 0u;
            client_state_ = Atom("WM_STATE");
            if (!TrackClient()) {
                return std::unexpected(WindowError::InvalidSurface);
            }
        } else {
            auto screens = xcb_setup_roots_iterator(xcb_get_setup(connection_));
            while (screens.rem && screen-- > 0) {
                xcb_screen_next(&screens);
            }
            if (!screens.rem) {
                return std::unexpected(WindowError::Unavailable);
            }
            root_ = screens.data->root;
            client_ = window_;
        }
        const u32 attributes[]{background, XCB_EVENT_MASK_STRUCTURE_NOTIFY | XCB_EVENT_MASK_FOCUS_CHANGE |
                                               XCB_EVENT_MASK_PROPERTY_CHANGE};
        if (!Checked(xcb_create_window_checked(
                connection_, XCB_COPY_FROM_PARENT, window_, parent_ ? parent_ : root_, 0, 0,
                static_cast<u16>(surface.width), static_cast<u16>(surface.height), 0,
                XCB_WINDOW_CLASS_INPUT_OUTPUT, XCB_COPY_FROM_PARENT, XCB_CW_BACK_PIXEL | XCB_CW_EVENT_MASK,
                attributes))) {
            return std::unexpected(WindowError::Unavailable);
        }
        if (!parent_) {
            protocols_ = Atom("WM_PROTOCOLS");
            delete_window_ = Atom("WM_DELETE_WINDOW");
            if (!protocols_ || !delete_window_ ||
                !Checked(xcb_change_property_checked(connection_, XCB_PROP_MODE_REPLACE, window_, protocols_,
                                                     XCB_ATOM_ATOM, 32, 1, &delete_window_))) {
                return std::unexpected(WindowError::Unavailable);
            }
            constexpr std::string_view kTitle = "Lichii";
            xcb_change_property(connection_, XCB_PROP_MODE_REPLACE, window_, XCB_ATOM_WM_NAME,
                                XCB_ATOM_STRING, 8, kTitle.size(), kTitle.data());
        }
        if (!Checked(xcb_map_window_checked(connection_, window_))) {
            return std::unexpected(WindowError::Unavailable);
        }
        native = XcbSurface{connection_, window_};
        state.width = surface.width;
        state.height = surface.height;
        state.scale = surface.scale;
        const auto focus =
            Reply(xcb_get_input_focus_reply(connection_, xcb_get_input_focus(connection_), nullptr));
        state.focused = focus && (focus->focus == client_ || (parent_ && focus->focus == parent_) ||
                                  focus->focus == window_);
        const auto* extension = xcb_get_extension_data(connection_, &xcb_randr_id);
        if (extension && extension->present) {
            const auto version = Reply(xcb_randr_query_version_reply(
                connection_, xcb_randr_query_version(connection_, 1, 3), nullptr));
            if (version && (version->major_version > 1 || version->minor_version >= 3)) {
                randr_event_ = extension->first_event;
                xcb_randr_select_input(
                    connection_, root_,
                    XCB_RANDR_NOTIFY_MASK_SCREEN_CHANGE | XCB_RANDR_NOTIFY_MASK_CRTC_CHANGE |
                        XCB_RANDR_NOTIFY_MASK_OUTPUT_CHANGE | XCB_RANDR_NOTIFY_MASK_OUTPUT_PROPERTY);
                state.display = QueryDisplay();
            }
        }
        return {};
    }

    WindowResult Resize(const LxSurface& surface) override {
        if (surface.width > UINT16_MAX || surface.height > UINT16_MAX) {
            return std::unexpected(WindowError::InvalidSurface);
        }
        const u32 size[]{surface.width, surface.height};
        if (!Checked(xcb_configure_window_checked(
                connection_, window_, XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, size))) {
            return std::unexpected(WindowError::Unavailable);
        }
        state.width = surface.width;
        state.height = surface.height;
        state.scale = surface.scale;
        return {};
    }

    WindowResult SetFullscreen(bool fullscreen) override {
        xcb_client_message_event_t event{};
        event.response_type = XCB_CLIENT_MESSAGE;
        event.format = 32;
        event.window = client_;
        event.type = wm_state_;
        event.data.data32[0] = fullscreen ? 1 : 0;
        event.data.data32[1] = fullscreen_;
        event.data.data32[3] = 1;
        if (!Checked(xcb_send_event_checked(connection_, false, root_,
                                            XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT |
                                                XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY,
                                            reinterpret_cast<char*>(&event)))) {
            return std::unexpected(WindowError::Unavailable);
        }
        return {};
    }

    void Poll() override {
        bool display_changed = false;
        bool hierarchy_changed = false;
        while (auto event = Reply(xcb_poll_for_event(connection_))) {
            const int type = event->response_type & 0x7f;
            switch (type) {
            case XCB_CLIENT_MESSAGE: {
                const auto& message = *reinterpret_cast<xcb_client_message_event_t*>(event.get());
                if (!parent_ && message.window == window_ && message.type == protocols_ &&
                    message.format == 32 && message.data.data32[0] == delete_window_) {
                    close_requested = true;
                }
                break;
            }
            case XCB_DESTROY_NOTIFY: {
                const auto destroyed = reinterpret_cast<xcb_destroy_notify_event_t*>(event.get())->window;
                if (destroyed == window_ || destroyed == parent_) {
                    lost = true;
                    return;
                }
                break;
            }
            case XCB_REPARENT_NOTIFY:
                hierarchy_changed = true;
                display_changed = true;
                break;
            case XCB_CONFIGURE_NOTIFY: {
                const auto& configure = *reinterpret_cast<xcb_configure_notify_event_t*>(event.get());
                if (configure.window == parent_) {
                    if (parent_width_ != configure.width || parent_height_ != configure.height) {
                        parent_width_ = configure.width;
                        parent_height_ = configure.height;
                        const u32 size[]{parent_width_, parent_height_};
                        xcb_configure_window(connection_, window_,
                                             XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, size);
                        xcb_flush(connection_);
                    }
                } else if (configure.window == window_) {
                    state.width = configure.width;
                    state.height = configure.height;
                }
                display_changed = true;
                break;
            }
            case XCB_FOCUS_IN:
            case XCB_FOCUS_OUT:
                state.focused = type == XCB_FOCUS_IN;
                break;
            case XCB_PROPERTY_NOTIFY: {
                const auto& property = *reinterpret_cast<xcb_property_notify_event_t*>(event.get());
                if (property.atom == client_state_) {
                    hierarchy_changed = true;
                } else if (property.window == client_ && property.atom == wm_state_) {
                    UpdateFullscreen();
                }
                break;
            }
            default:
                display_changed |= type == randr_event_ || type == randr_event_ + XCB_RANDR_NOTIFY;
            }
        }
        lost = xcb_connection_has_error(connection_) != 0 || (parent_ && hierarchy_changed && !TrackClient());
        if (display_changed && randr_event_ && !lost) {
            state.display = QueryDisplay();
        }
    }

private:
    bool Checked(xcb_void_cookie_t cookie) {
        return !Reply(xcb_request_check(connection_, cookie)) && !xcb_connection_has_error(connection_);
    }

    xcb_atom_t Atom(std::string_view name) {
        const auto cookie = xcb_intern_atom(connection_, false, static_cast<u16>(name.size()), name.data());
        const auto reply = Reply(xcb_intern_atom_reply(connection_, cookie, nullptr));
        return reply ? reply->atom : XCB_NONE;
    }

    bool TrackClient() {
        constexpr u32 none = 0;
        for (const auto ancestor : ancestors_) {
            xcb_change_window_attributes(connection_, ancestor, XCB_CW_EVENT_MASK, &none);
        }
        ancestors_.clear();
        client_ = XCB_NONE;
        for (auto id = parent_; id != root_;) {
            if (std::ranges::contains(ancestors_, id)) {
                return false;
            }
            ancestors_.push_back(id);
            constexpr u32 events = XCB_EVENT_MASK_STRUCTURE_NOTIFY | XCB_EVENT_MASK_PROPERTY_CHANGE;
            xcb_change_window_attributes(connection_, id, XCB_CW_EVENT_MASK, &events);
            const auto tree =
                Reply(xcb_query_tree_reply(connection_, xcb_query_tree(connection_, id), nullptr));
            if (!tree) {
                return false;
            }
            if (!client_) {
                const auto cookie =
                    xcb_get_property(connection_, false, id, client_state_, client_state_, 0, 0);
                const auto state_property = Reply(xcb_get_property_reply(connection_, cookie, nullptr));
                if ((state_property && state_property->type == client_state_) || tree->parent == root_) {
                    client_ = id;
                }
            }
            id = tree->parent;
        }
        if (!client_) {
            return false;
        }
        constexpr u32 events =
            XCB_EVENT_MASK_STRUCTURE_NOTIFY | XCB_EVENT_MASK_PROPERTY_CHANGE | XCB_EVENT_MASK_FOCUS_CHANGE;
        xcb_change_window_attributes(connection_, client_, XCB_CW_EVENT_MASK, &events);
        xcb_change_window_attributes(connection_, parent_, XCB_CW_EVENT_MASK, &events);
        UpdateFullscreen();
        return true;
    }

    void UpdateFullscreen() {
        const auto cookie = xcb_get_property(connection_, false, client_, wm_state_, XCB_ATOM_ATOM, 0, 256);
        const auto reply = Reply(xcb_get_property_reply(connection_, cookie, nullptr));
        if (reply && reply->format == 32 && reply->type == XCB_ATOM_ATOM) {
            const auto* atoms = static_cast<xcb_atom_t*>(xcb_get_property_value(reply.get()));
            state.fullscreen = std::ranges::contains(std::span(atoms, reply->value_len), fullscreen_);
        } else {
            state.fullscreen = false;
        }
    }

    Display QueryDisplay() {
        const auto position = Reply(xcb_translate_coordinates_reply(
            connection_, xcb_translate_coordinates(connection_, window_, root_, 0, 0), nullptr));
        const auto resources = Reply(xcb_randr_get_screen_resources_current_reply(
            connection_, xcb_randr_get_screen_resources_current(connection_, root_), nullptr));
        if (!position || !resources) {
            return {};
        }
        const int x = position->dst_x + static_cast<int>(state.width / 2);
        const int y = position->dst_y + static_cast<int>(state.height / 2);
        const auto* crtcs = xcb_randr_get_screen_resources_current_crtcs(resources.get());
        for (const auto crtc : std::span(crtcs, resources->num_crtcs)) {
            const auto info = Reply(xcb_randr_get_crtc_info_reply(
                connection_, xcb_randr_get_crtc_info(connection_, crtc, resources->config_timestamp),
                nullptr));
            if (!info || !info->num_outputs || x < info->x || y < info->y || x >= info->x + info->width ||
                y >= info->y + info->height) {
                continue;
            }
            Display display;
            const auto* modes = xcb_randr_get_screen_resources_current_modes(resources.get());
            for (const auto& mode : std::span(modes, resources->num_modes)) {
                if (mode.id == info->mode && mode.dot_clock && mode.htotal && mode.vtotal) {
                    f64 rate = static_cast<f64>(mode.dot_clock) / mode.htotal / mode.vtotal;
                    if (mode.mode_flags & XCB_RANDR_MODE_FLAG_INTERLACE) {
                        rate *= 2;
                    }
                    if (mode.mode_flags & XCB_RANDR_MODE_FLAG_DOUBLE_SCAN) {
                        rate /= 2;
                    }
                    display.refresh_hz = rate;
                }
            }
            const auto output = *xcb_randr_get_crtc_info_outputs(info.get());
            const auto vrr = Reply(xcb_randr_get_output_property_reply(
                connection_,
                xcb_randr_get_output_property(connection_, output, Atom("vrr_capable"), XCB_ATOM_INTEGER, 0,
                                              1, false, false),
                nullptr));
            if (vrr && vrr->format == 32 && vrr->num_items == 1) {
                display.vrr_capable =
                    *reinterpret_cast<u32*>(xcb_randr_get_output_property_data(vrr.get())) != 0;
            }
            return display;
        }
        return {};
    }

    xcb_connection_t* connection_{};
    xcb_window_t root_{};
    xcb_window_t parent_{};
    std::vector<xcb_window_t> ancestors_;
    xcb_window_t client_{};
    xcb_atom_t client_state_{};
    xcb_atom_t protocols_{};
    xcb_atom_t delete_window_{};
    u16 parent_width_{};
    u16 parent_height_{};
    xcb_window_t window_{};
    xcb_atom_t wm_state_{};
    xcb_atom_t fullscreen_{};
    int randr_event_{};
};

} // namespace

OpenResult OpenX11(const LxSurface& surface) {
    auto window = std::make_unique<X11Window>();
    if (auto result = window->Create(surface); !result) {
        return std::unexpected(result.error());
    }
    return window;
}

} // namespace lichii::host
