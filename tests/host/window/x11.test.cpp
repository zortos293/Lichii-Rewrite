#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <signal.h>
#include <string_view>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>
#include <xcb/randr.h>
#include <xcb/xcb.h>

#include "host/window/window.hpp"

namespace lichii::host {
namespace {

template <class T>
auto Reply(T* reply) {
    REQUIRE(reply);
    return std::unique_ptr<T, decltype(&std::free)>(reply, std::free);
}

struct Frontend {
    xcb_connection_t* connection = xcb_connect(nullptr, nullptr);
    xcb_window_t parent = xcb_generate_id(connection);

    Frontend() {
        REQUIRE_FALSE(xcb_connection_has_error(connection));
        const auto* screen = xcb_setup_roots_iterator(xcb_get_setup(connection)).data;
        xcb_create_window(connection, XCB_COPY_FROM_PARENT, parent, screen->root, 0, 0, 320, 240, 0,
                          XCB_WINDOW_CLASS_INPUT_OUTPUT, XCB_COPY_FROM_PARENT, 0, nullptr);
        xcb_map_window(connection, parent);
        REQUIRE(Children() == 0);
    }

    ~Frontend() { xcb_disconnect(connection); }

    int Children() const {
        const auto reply =
            Reply(xcb_query_tree_reply(connection, xcb_query_tree(connection, parent), nullptr));
        return xcb_query_tree_children_length(reply.get());
    }

    void Focus() const {
        xcb_set_input_focus(connection, XCB_INPUT_FOCUS_PARENT, parent, XCB_CURRENT_TIME);
        const auto reply =
            Reply(xcb_get_input_focus_reply(connection, xcb_get_input_focus(connection), nullptr));
        REQUIRE(reply->focus == parent);
    }

    LxSurface Surface() const { return {LX_SURFACE_X11, 320, 240, 1, parent}; }

    xcb_atom_t Atom(std::string_view name) const {
        const auto cookie = xcb_intern_atom(connection, false, static_cast<u16>(name.size()), name.data());
        return Reply(xcb_intern_atom_reply(connection, cookie, nullptr))->atom;
    }
};

void PollUntil(Window& window, const auto& done) {
    using namespace std::chrono_literals;
    const auto end = std::chrono::steady_clock::now() + 3s;
    while (!done() && std::chrono::steady_clock::now() < end) {
        window.Poll();
        std::this_thread::sleep_for(1ms);
    }
    REQUIRE(done());
}

TEST_CASE("An owned X11 window maps on the root and asks the session to close") {
    Frontend front;
    bool closed = false;
    Window window([&](WindowEvent event) { closed |= event == WindowEvent::CloseRequested; });
    REQUIRE(window.SetSurface({LX_SURFACE_OWN_WINDOW, 320, 240, 1, 0}));
    const auto id = std::get<XcbSurface>(window.Native()).window;
    auto* x = front.connection;
    const auto tree = Reply(xcb_query_tree_reply(x, xcb_query_tree(x, id), nullptr));
    REQUIRE(tree->parent == tree->root);
    const auto attributes =
        Reply(xcb_get_window_attributes_reply(x, xcb_get_window_attributes(x, id), nullptr));
    REQUIRE(attributes->map_state == XCB_MAP_STATE_VIEWABLE);
    const u32 size[]{400, 300};
    xcb_configure_window(x, id, XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, size);
    xcb_flush(x);
    PollUntil(window, [&] { return window.State().width == 400 && window.State().height == 300; });
    const auto protocols = front.Atom("WM_PROTOCOLS");
    const auto close = front.Atom("WM_DELETE_WINDOW");
    const auto property = Reply(
        xcb_get_property_reply(x, xcb_get_property(x, false, id, protocols, XCB_ATOM_ATOM, 0, 1), nullptr));
    REQUIRE(property->format == 32);
    REQUIRE(property->value_len == 1);
    REQUIRE(*static_cast<xcb_atom_t*>(xcb_get_property_value(property.get())) == close);
    xcb_client_message_event_t event{};
    event.response_type = XCB_CLIENT_MESSAGE;
    event.format = 32;
    event.window = id;
    event.type = protocols;
    event.data.data32[0] = close;
    xcb_send_event(x, false, id, XCB_EVENT_MASK_NO_EVENT, reinterpret_cast<char*>(&event));
    xcb_flush(x);
    PollUntil(window, [&] { return closed; });
    REQUIRE(std::get<XcbSurface>(window.Native()).window == id);
}

TEST_CASE("A second X connection reads back the game pattern from the embedded child") {
    Frontend front;
    Window window;
    REQUIRE(window.SetSurface(front.Surface()));
    const auto [connection, child] = std::get<XcbSurface>(window.Native());
    REQUIRE(front.Children() == 1);
    const auto tree =
        Reply(xcb_query_tree_reply(front.connection, xcb_query_tree(front.connection, child), nullptr));
    REQUIRE(tree->parent == front.parent);
    const auto gc = xcb_generate_id(connection);
    xcb_create_gc(connection, gc, child, 0, nullptr);
    for (i16 i = 0; i < 4; ++i) {
        const u32 pixel = 0x123456u + static_cast<u32>(i) * 0x321010u;
        xcb_change_gc(connection, gc, XCB_GC_FOREGROUND, &pixel);
        const xcb_rectangle_t rect{static_cast<i16>(i * 80), 0, 80, 240};
        xcb_poly_fill_rectangle(connection, child, gc, 1, &rect);
    }
    xcb_free_gc(connection, gc);
    Reply(xcb_get_input_focus_reply(connection, xcb_get_input_focus(connection), nullptr));
    const auto image = Reply(xcb_get_image_reply(
        front.connection,
        xcb_get_image(front.connection, XCB_IMAGE_FORMAT_Z_PIXMAP, child, 0, 0, 320, 240, UINT32_MAX),
        nullptr));
    REQUIRE(xcb_get_image_data_length(image.get()) == 320 * 240 * 4);
    for (u32 i = 0; i < 320 * 240; ++i) {
        u32 pixel{};
        std::memcpy(&pixel, xcb_get_image_data(image.get()) + i * 4, 4);
        if ((pixel & 0xffffffu) != 0x123456u + (i % 320 / 80) * 0x321010u) {
            FAIL("Bad pixel " << i);
        }
    }
}

TEST_CASE("X11 tracks parent geometry, focus, scale, loss and replacement") {
    Frontend front;
    std::vector<WindowEvent> events;
    Window window([&](WindowEvent event) {
        if (event == WindowEvent::SurfaceLost) {
            REQUIRE(std::holds_alternative<XcbSurface>(window.Native()));
        }
        events.push_back(event);
    });
    REQUIRE(window.SetSurface(front.Surface()));
    REQUIRE(events == std::vector{WindowEvent::SurfaceReplaced});
    const auto child = std::get<XcbSurface>(window.Native()).window;
    front.Focus();
    PollUntil(window, [&] { return window.State().focused; });
    REQUIRE(std::ranges::contains(events, WindowEvent::FocusChanged));
    const u32 size[]{400, 300};
    xcb_configure_window(front.connection, front.parent, XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT,
                         size);
    xcb_flush(front.connection);
    PollUntil(window, [&] { return window.State().width == 400 && window.State().height == 300; });
    REQUIRE(std::ranges::contains(events, WindowEvent::Resized));
    REQUIRE(window.SetSurface({LX_SURFACE_X11, 400, 300, 1.5f, front.parent}));
    REQUIRE(window.State().scale == 1.5f);
    REQUIRE(events.back() == WindowEvent::ScaleChanged);
    REQUIRE_FALSE(window.SetSurface({LX_SURFACE_X11, 400, 300, 1, UINT64_MAX}));
    REQUIRE(std::get<XcbSurface>(window.Native()).window == child);
    xcb_destroy_window(front.connection, front.parent);
    xcb_flush(front.connection);
    PollUntil(window, [&] { return events.back() == WindowEvent::SurfaceLost; });
    REQUIRE(std::holds_alternative<std::monostate>(window.Native()));
    Frontend replacement;
    REQUIRE(window.SetSurface(replacement.Surface()));
    REQUIRE(events.back() == WindowEvent::SurfaceReplaced);
    REQUIRE(window.SetSurface({}));
    REQUIRE(events.back() == WindowEvent::SurfaceLost);
    REQUIRE(std::ranges::count(events, WindowEvent::SurfaceLost) == 2);
}

TEST_CASE("Replacing an X11 parent retires the old drawable before publishing its successor") {
    Frontend first;
    Frontend second;
    std::vector<WindowEvent> events;
    Window window([&](WindowEvent event) {
        const auto [connection, child] = std::get<XcbSurface>(window.Native());
        const auto tree = Reply(xcb_query_tree_reply(connection, xcb_query_tree(connection, child), nullptr));
        REQUIRE(tree->parent == (events.size() < 2 ? first.parent : second.parent));
        events.push_back(event);
    });
    REQUIRE(window.SetSurface(first.Surface()));
    REQUIRE(window.SetSurface(second.Surface()));
    REQUIRE(events == std::vector{WindowEvent::SurfaceReplaced, WindowEvent::SurfaceLost,
                                  WindowEvent::SurfaceReplaced});
    window.LoseSurface();
    REQUIRE(events.back() == WindowEvent::SurfaceLost);
}

TEST_CASE("X11 reports fullscreen confirmation and changes to the output's VRR property") {
    Frontend front;
    std::vector<WindowEvent> events;
    Window window([&](WindowEvent event) { events.push_back(event); });
    REQUIRE(window.SetSurface(front.Surface()));
    REQUIRE(window.SetFullscreen(true));
    REQUIRE_FALSE(window.State().fullscreen);
    const auto fullscreen = front.Atom("_NET_WM_STATE_FULLSCREEN");
    xcb_change_property(front.connection, XCB_PROP_MODE_REPLACE, front.parent, front.Atom("_NET_WM_STATE"),
                        XCB_ATOM_ATOM, 32, 1, &fullscreen);
    xcb_flush(front.connection);
    PollUntil(window, [&] { return window.State().fullscreen; });
    REQUIRE(std::ranges::contains(events, WindowEvent::FullscreenChanged));

    const auto root = xcb_setup_roots_iterator(xcb_get_setup(front.connection)).data->root;
    const auto resources = Reply(xcb_randr_get_screen_resources_current_reply(
        front.connection, xcb_randr_get_screen_resources_current(front.connection, root), nullptr));
    REQUIRE(resources->num_outputs == 1);
    const auto output = *xcb_randr_get_screen_resources_current_outputs(resources.get());
    const auto vrr = front.Atom("vrr_capable");
    for (const u32 value : {1u, 0u}) {
        xcb_randr_change_output_property(front.connection, output, vrr, XCB_ATOM_INTEGER, 32,
                                         XCB_PROP_MODE_REPLACE, 1, &value);
        xcb_flush(front.connection);
        PollUntil(window, [&] { return window.State().display.vrr_capable == (value != 0); });
    }
    REQUIRE(std::ranges::count(events, WindowEvent::DisplayChanged) == 2);
}

TEST_CASE("X11 fullscreen targets the managed client, not its frame or embedded widget") {
    Frontend front;
    const auto root = xcb_setup_roots_iterator(xcb_get_setup(front.connection)).data->root;
    const auto child = [&](xcb_window_t parent) {
        const auto id = xcb_generate_id(front.connection);
        xcb_create_window(front.connection, XCB_COPY_FROM_PARENT, id, parent, 0, 0, 200, 150, 0,
                          XCB_WINDOW_CLASS_INPUT_OUTPUT, XCB_COPY_FROM_PARENT, 0, nullptr);
        xcb_map_window(front.connection, id);
        return id;
    };
    const auto client = child(front.parent);
    const auto widget = child(client);
    const auto wm_state = front.Atom("WM_STATE");
    const u32 normal[]{1, XCB_NONE};
    xcb_change_property(front.connection, XCB_PROP_MODE_REPLACE, client, wm_state, wm_state, 32, 2, normal);
    const u32 mask = XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY;
    xcb_change_window_attributes(front.connection, root, XCB_CW_EVENT_MASK, &mask);
    REQUIRE(front.Children() == 1);

    Window window;
    REQUIRE(window.SetSurface({LX_SURFACE_X11, 200, 150, 1, widget}));
    REQUIRE(window.SetFullscreen(true));
    const auto message = Reply(xcb_poll_for_event(front.connection));
    REQUIRE((message->response_type & 0x7f) == XCB_CLIENT_MESSAGE);
    const auto& request = *reinterpret_cast<xcb_client_message_event_t*>(message.get());
    REQUIRE(request.window == client);
    REQUIRE(request.type == front.Atom("_NET_WM_STATE"));
    REQUIRE(request.data.data32[1] == front.Atom("_NET_WM_STATE_FULLSCREEN"));
    xcb_change_property(front.connection, XCB_PROP_MODE_REPLACE, client, request.type, XCB_ATOM_ATOM, 32, 1,
                        &request.data.data32[1]);
    xcb_flush(front.connection);
    PollUntil(window, [&] { return window.State().fullscreen; });
    REQUIRE(window.State().width == 200);

    const auto resources = Reply(xcb_randr_get_screen_resources_current_reply(
        front.connection, xcb_randr_get_screen_resources_current(front.connection, root), nullptr));
    REQUIRE(resources->num_outputs == 1);
    const auto output = *xcb_randr_get_screen_resources_current_outputs(resources.get());
    const u32 enabled = 1;
    xcb_randr_change_output_property(front.connection, output, front.Atom("vrr_capable"), XCB_ATOM_INTEGER,
                                     32, XCB_PROP_MODE_REPLACE, 1, &enabled);
    xcb_flush(front.connection);
    PollUntil(window, [&] { return window.State().display.vrr_capable == true; });
    const u32 offscreen = 2000;
    xcb_configure_window(front.connection, front.parent, XCB_CONFIG_WINDOW_X, &offscreen);
    xcb_flush(front.connection);
    PollUntil(window, [&] { return !window.State().display.vrr_capable.has_value(); });
    REQUIRE(window.State().width == 200);
    xcb_randr_delete_output_property(front.connection, output, front.Atom("vrr_capable"));
    REQUIRE(front.Children() == 1);
}

TEST_CASE("The X11 frontend still handles focus and resize with a stopped then killed emulator") {
    Frontend front;
    const auto pid = fork();
    if (pid == 0) {
        Window game;
        if (!game.SetSurface(front.Surface())) {
            _exit(1);
        }
        raise(SIGSTOP);
        _exit(2);
    }
    REQUIRE(pid > 0);
    int status{};
    REQUIRE(waitpid(pid, &status, WUNTRACED) == pid);
    REQUIRE(WIFSTOPPED(status));
    CHECK(front.Children() == 1);
    const u32 size[]{420, 310};
    xcb_configure_window(front.connection, front.parent, XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT,
                         size);
    front.Focus();
    const auto geometry = Reply(
        xcb_get_geometry_reply(front.connection, xcb_get_geometry(front.connection, front.parent), nullptr));
    CHECK(geometry->width == 420);
    REQUIRE(kill(pid, SIGKILL) == 0);
    REQUIRE(waitpid(pid, &status, 0) == pid);
    REQUIRE(WIFSIGNALED(status));
    REQUIRE(WTERMSIG(status) == SIGKILL);
    front.Focus();
    REQUIRE(front.Children() == 0);
}

} // namespace
} // namespace lichii::host
