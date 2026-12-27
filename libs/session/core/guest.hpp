#pragma once

#include <chrono>
#include <functional>
#include <memory>
#include <optional>

#include "session/message.hpp"

namespace lichii::os::loader {
struct Loaded;
}

namespace lichii::os::fs::vfs {
class Volume;
}

namespace lichii::os::service {
class ServiceRegistry;
}

namespace lichii::session {

enum class GuestInput { Nro, Amberlith, ExeFs };
enum class WindowPolicy { Optional, RequireIfRequested };

struct GuestOptions {
    u32 memory_gb = 4;
    GuestInput input = GuestInput::Nro;
    std::function<std::optional<Fatal>()> mount_romfs{};
    std::shared_ptr<os::fs::vfs::Volume> sd{};
};

class Guest {
public:
    explicit Guest(LxSurface surface = {}, WindowPolicy policy = WindowPolicy::Optional);
    ~Guest();

    std::optional<Fatal> Start(const Boot& boot, std::shared_ptr<os::service::ServiceRegistry> services,
                               GuestOptions options = {});
    bool IsAmberlith() const { return amberlith_; }
    std::optional<Fatal> Restart(std::shared_ptr<os::service::ServiceRegistry> services);
    bool WaitUntil(std::chrono::steady_clock::time_point deadline);
    void Stop();
    std::optional<Fatal> Join();
    SessionSnapshot Snapshot() const;
    u64 PresentedFrames() const { return presented_frames_; }

private:
    std::optional<Fatal> StartNro(std::shared_ptr<os::service::ServiceRegistry> services);
    std::optional<Fatal> StartImage(os::loader::Loaded image,
                                    std::shared_ptr<os::service::ServiceRegistry> services);
    struct Run;
    LxSurface surface_;
    bool require_window_;
    std::shared_ptr<const std::vector<u8>> source_;
    std::shared_ptr<os::fs::vfs::Volume> sd_;
    u32 memory_gb_{};
    bool amberlith_ = false;
    std::unique_ptr<Run> run_;
    SessionSnapshot snapshot_{};
    u64 presented_frames_{};
    std::optional<Fatal> failure_;
};

} // namespace lichii::session
