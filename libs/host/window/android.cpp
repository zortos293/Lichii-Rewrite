#include "host/window/backend.hpp"

#include <android/native_window.h>

namespace lichii::host {
namespace {

class AndroidWindow final : public WindowBackend {
public:
    explicit AndroidWindow(const LxSurface& surface)
        : window_(reinterpret_cast<ANativeWindow*>(surface.handle)) {
        ANativeWindow_acquire(window_);
        native = AndroidSurface{window_};
        Resize(surface);
    }

    ~AndroidWindow() override { ANativeWindow_release(window_); }

    WindowResult Resize(const LxSurface& surface) override {
        state.width = surface.width;
        state.height = surface.height;
        state.scale = surface.scale;
        return {};
    }

    void Poll() override {
        lost = ANativeWindow_getWidth(window_) < 0 || ANativeWindow_getHeight(window_) < 0;
    }

private:
    ANativeWindow* window_;
};

} // namespace

OpenResult OpenAndroid(const LxSurface& surface) {
    auto window = std::make_unique<AndroidWindow>(surface);
    window->Poll();
    if (window->lost) {
        return std::unexpected(WindowError::Unavailable);
    }
    return window;
}

} // namespace lichii::host
