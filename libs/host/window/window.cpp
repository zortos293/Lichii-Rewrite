#include "host/window/window.hpp"

#include <cmath>
#include <utility>

#include "host/window/backend.hpp"

namespace lichii::host {
namespace {

OpenResult Open(const LxSurface& surface) {
    switch (surface.kind) {
#if defined(__ANDROID__)
    case LX_SURFACE_ANDROID:
        return OpenAndroid(surface);
#elif defined(__linux__)
    case LX_SURFACE_X11:
        return OpenX11(surface);
    case LX_SURFACE_OWN_WINDOW:
        if (auto window = OpenWayland(surface)) {
            return window;
        }
        return OpenX11(surface);
#elif defined(_WIN32)
    case LX_SURFACE_WIN32:
    case LX_SURFACE_OWN_WINDOW:
        return OpenWin32(surface);
#endif
    default:
        return std::unexpected(WindowError::Unsupported);
    }
}

} // namespace

Window::Window(Listener listener) : listener_(std::move(listener)) {}
Window::~Window() = default;

WindowResult Window::SetSurface(const LxSurface& surface) {
    if (surface.kind == LX_SURFACE_NONE) {
        LoseSurface();
        return {};
    }
    if (!std::isfinite(surface.scale) || surface.scale <= 0 || surface.width == 0 || surface.height == 0 ||
        surface.width > INT32_MAX || surface.height > INT32_MAX ||
        (surface.kind != LX_SURFACE_OWN_WINDOW && !surface.handle)) {
        return std::unexpected(WindowError::InvalidSurface);
    }
    if (backend_ && surface.kind == request_.kind && surface.handle == request_.handle) {
        if (auto result = backend_->Resize(surface); !result) {
            return result;
        }
        request_ = surface;
        Publish(backend_->state);
        return {};
    }
    auto next = Open(surface);
    if (!next) {
        return std::unexpected(next.error());
    }
    LoseSurface();
    request_ = surface;
    backend_ = std::move(*next);
    state_ = backend_->state;
    Emit(WindowEvent::SurfaceReplaced);
    return {};
}

void Window::LoseSurface() {
    if (backend_) {
        Emit(WindowEvent::SurfaceLost);
        backend_.reset();
        state_ = {};
        request_ = {};
    }
}

WindowResult Window::SetFullscreen(bool fullscreen) {
    if (!backend_) {
        return std::unexpected(WindowError::Unavailable);
    }
    auto result = backend_->SetFullscreen(fullscreen);
    Publish(backend_->state);
    return result;
}

void Window::Poll() {
    if (!backend_) {
        return;
    }
    backend_->Poll();
    if (backend_->lost) {
        LoseSurface();
        return;
    }
    Publish(backend_->state);
    if (std::exchange(backend_->close_requested, false)) {
        Emit(WindowEvent::CloseRequested);
    }
}

NativeSurface Window::Native() const {
    return backend_ ? backend_->native : NativeSurface{};
}

void Window::Emit(WindowEvent event) const {
    if (listener_) {
        listener_(event);
    }
}

void Window::Publish(const WindowState& next) {
    const auto old = std::exchange(state_, next);
    if (old.width != next.width || old.height != next.height) {
        Emit(WindowEvent::Resized);
    }
    if (old.scale != next.scale) {
        Emit(WindowEvent::ScaleChanged);
    }
    if (old.focused != next.focused) {
        Emit(WindowEvent::FocusChanged);
    }
    if (old.fullscreen != next.fullscreen) {
        Emit(WindowEvent::FullscreenChanged);
    }
    if (old.display != next.display) {
        Emit(WindowEvent::DisplayChanged);
    }
}

} // namespace lichii::host
