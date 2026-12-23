#pragma once

#include <expected>
#include <functional>
#include <memory>
#include <optional>

#include "host/window/native/surface.hpp"
#include "session/lichii.h"

namespace lichii::host {

struct Display {
    std::optional<f64> refresh_hz;
    std::optional<bool> vrr_capable;
    std::optional<bool> hdr_capable;
    bool operator==(const Display&) const = default;
};

struct WindowState {
    u32 width{};
    u32 height{};
    f32 scale{1};
    bool focused{};
    bool fullscreen{};
    Display display;
};

enum class WindowEvent {
    SurfaceLost,
    SurfaceReplaced,
    Resized,
    ScaleChanged,
    FocusChanged,
    FullscreenChanged,
    DisplayChanged,
    CloseRequested,
};

enum class WindowError { InvalidSurface, Unsupported, Unavailable };
using WindowResult = std::expected<void, WindowError>;

class WindowBackend;

class Window {
public:
    using Listener = std::function<void(WindowEvent)>;
    explicit Window(Listener listener = {});
    ~Window();

    WindowResult SetSurface(const LxSurface& surface);
    WindowResult SetFullscreen(bool fullscreen);
    void LoseSurface();
    void Poll();

    NativeSurface Native() const;
    const WindowState& State() const { return state_; }

private:
    void Emit(WindowEvent event) const;
    void Publish(const WindowState& next);

    Listener listener_;
    std::unique_ptr<WindowBackend> backend_;
    WindowState state_;
    LxSurface request_{};
};

} // namespace lichii::host
