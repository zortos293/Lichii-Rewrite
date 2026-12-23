#include "host/window/backend.hpp"

#include <vector>
#include <windows.h>

namespace lichii::host {
namespace {

class PixelCoordinates {
public:
    ~PixelCoordinates() {
        if (previous_) {
            SetThreadDpiAwarenessContext(previous_);
        }
    }

private:
    DPI_AWARENESS_CONTEXT previous_ =
        SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
};

Display QueryDisplay(HMONITOR monitor) {
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, &info)) {
        return {};
    }
    Display display;
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1) {
        display.refresh_hz = mode.dmDisplayFrequency;
    }
    UINT32 paths{}, modes{};
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &paths, &modes) != ERROR_SUCCESS) {
        return display;
    }
    std::vector<DISPLAYCONFIG_PATH_INFO> path_info(paths);
    std::vector<DISPLAYCONFIG_MODE_INFO> mode_info(modes);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &paths, path_info.data(), &modes, mode_info.data(),
                           nullptr) != ERROR_SUCCESS) {
        return display;
    }
    for (UINT32 i = 0; i < paths; ++i) {
        const auto& [source, target, flags] = path_info[i];
        DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
        name.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(name), source.adapterId, source.id};
        if (DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS ||
            wcscmp(name.viewGdiDeviceName, info.szDevice) != 0) {
            continue;
        }
        if (target.refreshRate.Numerator && target.refreshRate.Denominator) {
            display.refresh_hz =
                static_cast<f64>(target.refreshRate.Numerator) / target.refreshRate.Denominator;
        }
        DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2 color{};
        color.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2, sizeof(color), target.adapterId,
                        target.id};
        if (DisplayConfigGetDeviceInfo(&color.header) == ERROR_SUCCESS) {
            display.hdr_capable = color.highDynamicRangeSupported != 0;
        }
        break;
    }
    return display;
}

class Win32Window final : public WindowBackend {
public:
    ~Win32Window() override {
        if (window_) {
            DestroyWindow(window_);
        }
    }

    WindowResult Create(const LxSurface& surface) {
        const auto instance = GetModuleHandleW(nullptr);
        static const ATOM atom = Register(instance);
        if (!atom) {
            return std::unexpected(WindowError::Unavailable);
        }
        const PixelCoordinates pixels;
        int x = CW_USEDEFAULT;
        int y = CW_USEDEFAULT;
        if (surface.kind == LX_SURFACE_WIN32) {
            RECT bounds{};
            if (!GetWindowRect(reinterpret_cast<HWND>(surface.handle), &bounds)) {
                return std::unexpected(WindowError::InvalidSurface);
            }
            x = bounds.left;
            y = bounds.top;
        }
        const HWND window = CreateWindowExW(0, L"LichiiGame", L"Lichii", WS_OVERLAPPEDWINDOW, x, y,
                                            CW_USEDEFAULT, CW_USEDEFAULT, nullptr, nullptr, instance, this);
        if (!window) {
            return std::unexpected(WindowError::Unavailable);
        }
        native = Win32Surface{instance, window};
        state.scale = static_cast<f32>(GetDpiForWindow(window)) / 96;
        if (auto result = Resize(surface); !result) {
            return result;
        }
        ShowWindow(window, SW_SHOW);
        UpdateDisplay();
        return {};
    }

    WindowResult Resize(const LxSurface& surface) override {
        if (surface.width > UINT16_MAX || surface.height > UINT16_MAX) {
            return std::unexpected(WindowError::InvalidSurface);
        }
        if (state.fullscreen) {
            return std::unexpected(WindowError::Unavailable);
        }
        const PixelCoordinates pixels;
        RECT rect{0, 0, static_cast<LONG>(surface.width), static_cast<LONG>(surface.height)};
        if (!AdjustWindowRectExForDpi(&rect, WS_OVERLAPPEDWINDOW, false, 0, GetDpiForWindow(window_)) ||
            !SetWindowPos(window_, nullptr, 0, 0, rect.right - rect.left, rect.bottom - rect.top,
                          SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE)) {
            return std::unexpected(WindowError::Unavailable);
        }
        return {};
    }

    WindowResult SetFullscreen(bool fullscreen) override {
        if (fullscreen == state.fullscreen) {
            return {};
        }
        const PixelCoordinates pixels;
        RECT bounds = windowed_;
        if (fullscreen) {
            MONITORINFO info{};
            info.cbSize = sizeof(info);
            if (!GetWindowRect(window_, &windowed_) ||
                !GetMonitorInfoW(MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST), &info)) {
                return std::unexpected(WindowError::Unavailable);
            }
            bounds = info.rcMonitor;
        }
        const auto style = GetWindowLongPtrW(window_, GWL_STYLE);
        if (!SetWindowLongPtrW(window_, GWL_STYLE,
                               fullscreen ? style & ~WS_OVERLAPPEDWINDOW : style | WS_OVERLAPPEDWINDOW)) {
            return std::unexpected(WindowError::Unavailable);
        }
        if (!SetWindowPos(window_, nullptr, bounds.left, bounds.top, bounds.right - bounds.left,
                          bounds.bottom - bounds.top, SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE)) {
            SetWindowLongPtrW(window_, GWL_STYLE, style);
            return std::unexpected(WindowError::Unavailable);
        }
        state.fullscreen = fullscreen;
        return {};
    }

    void Poll() override {
        MSG message{};
        while (window_ && PeekMessageW(&message, window_, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT) {
                close_requested = true;
                break;
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (window_) {
            UpdateDisplay();
        }
    }

private:
    static ATOM Register(HINSTANCE instance) {
        WNDCLASSW type{};
        type.lpfnWndProc = Procedure;
        type.hInstance = instance;
        type.lpszClassName = L"LichiiGame";
        type.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
        return RegisterClassW(&type);
    }

    void UpdateDisplay() {
        const auto monitor = MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST);
        if (monitor != monitor_) {
            monitor_ = monitor;
            state.display = QueryDisplay(monitor);
        }
    }

    static LRESULT CALLBACK Procedure(HWND window, UINT message, WPARAM w, LPARAM l) {
        auto* self = reinterpret_cast<Win32Window*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            self = static_cast<Win32Window*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
            self->window_ = window;
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (self) {
            switch (message) {
            case WM_CLOSE:
                self->close_requested = true;
                return 0;
            case WM_NCDESTROY:
                self->window_ = nullptr;
                self->lost = true;
                break;
            case WM_SIZE:
                self->state.width = LOWORD(l);
                self->state.height = HIWORD(l);
                break;
            case WM_SETFOCUS:
            case WM_KILLFOCUS:
                self->state.focused = message == WM_SETFOCUS;
                break;
            case WM_DPICHANGED: {
                self->state.scale = static_cast<f32>(LOWORD(w)) / 96;
                const auto& rect = *reinterpret_cast<RECT*>(l);
                SetWindowPos(window, nullptr, rect.left, rect.top, rect.right - rect.left,
                             rect.bottom - rect.top, SWP_NOZORDER | SWP_NOACTIVATE);
                return 0;
            }
            case WM_SETTINGCHANGE:
            case WM_DISPLAYCHANGE:
                self->monitor_ = nullptr;
                break;
            }
        }
        return DefWindowProcW(window, message, w, l);
    }

    HWND window_{};
    HMONITOR monitor_{};
    RECT windowed_{};
};

} // namespace

OpenResult OpenWin32(const LxSurface& surface) {
    auto window = std::make_unique<Win32Window>();
    if (auto result = window->Create(surface); !result) {
        return std::unexpected(result.error());
    }
    return window;
}

} // namespace lichii::host
