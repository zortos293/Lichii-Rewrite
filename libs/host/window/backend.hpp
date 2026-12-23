#pragma once

#include "host/window/window.hpp"

namespace lichii::host {

class WindowBackend {
public:
    virtual ~WindowBackend() = default;
    virtual void Poll() = 0;
    virtual WindowResult Resize(const LxSurface& surface) = 0;
    virtual WindowResult SetFullscreen(bool) { return std::unexpected(WindowError::Unsupported); }

    WindowState state;
    NativeSurface native;
    bool lost{};
    bool close_requested{};
};

using OpenResult = std::expected<std::unique_ptr<WindowBackend>, WindowError>;
OpenResult OpenX11(const LxSurface& surface);
OpenResult OpenWayland(const LxSurface& surface);
OpenResult OpenWin32(const LxSurface& surface);
OpenResult OpenAndroid(const LxSurface& surface);

} // namespace lichii::host
