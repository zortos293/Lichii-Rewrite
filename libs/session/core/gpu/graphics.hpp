#pragma once

#include <atomic>
#include <semaphore>
#include <thread>

#include "gpu/memory/tracker.hpp"
#include "host/window/window.hpp"
#include "os/loader/loader.hpp"
#include "os/service/vi/register.hpp"
#include "os/svc/guest.hpp"

namespace lichii::session {

class Graphics {
public:
    static os::loader::NroRedirect Redirect();
    Graphics(const os::loader::Loaded& image, os::Ref<os::Process> process,
             os::service::ServiceRegistry& services, LxSurface surface);
    ~Graphics();

    os::svc::Thunks Calls();
    void Join();
    bool Closed() const { return closed_; }
    const std::string& FrameError() const { return frame_error_; }
    u64 PresentedFrames() const { return presented_frames_; }

private:
    void Serve();
    const u64 base_;
    const unsigned bits_;
    os::Ref<os::Process> process_;
    std::unique_ptr<gpu::memory::Tracker> tracker_;
    std::shared_ptr<os::service::vi::Display> display_;
    const LxSurface surface_;
    std::atomic_bool closed_{};
    u64 presented_frames_{};
    std::jthread refresh_;
    std::string failure_;
    std::string frame_error_;
    std::binary_semaphore ready_{0}, done_{0};
    cpu::Registers* request_{};
    std::shared_ptr<os::svc::ThunkWait> deferred_;
    std::thread owner_;
};

} // namespace lichii::session
