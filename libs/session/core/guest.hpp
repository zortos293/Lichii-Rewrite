#pragma once

#include <chrono>
#include <memory>
#include <optional>

#include "session/message.hpp"

namespace lichii::os::loader {
struct Loaded;
}

namespace lichii::os::service {
class ServiceRegistry;
}

namespace lichii::session {

enum class GuestInput { Nro, Amberlith, ExeFs };

struct GuestOptions {
    u32 memory_gb = 4;
    GuestInput input = GuestInput::Nro;
};

class Guest {
public:
    explicit Guest(LxSurface surface = {});
    ~Guest();

    std::optional<Fatal> Start(const Boot& boot, std::shared_ptr<os::service::ServiceRegistry> services,
                               GuestOptions options = {});
    bool IsAmberlith() const { return amberlith_; }
    std::optional<Fatal> Restart(std::shared_ptr<os::service::ServiceRegistry> services);
    bool WaitUntil(std::chrono::steady_clock::time_point deadline);
    void Stop();
    std::optional<Fatal> Join();
    SessionSnapshot Snapshot() const;

private:
    std::optional<Fatal> StartNro(std::shared_ptr<os::service::ServiceRegistry> services);
    std::optional<Fatal> StartImage(os::loader::Loaded image,
                                    std::shared_ptr<os::service::ServiceRegistry> services);
    struct Run;
    LxSurface surface_;
    std::vector<u8> source_;
    u32 memory_gb_{};
    bool amberlith_ = false;
    std::unique_ptr<Run> run_;
    SessionSnapshot snapshot_{};
    std::optional<Fatal> failure_;
};

} // namespace lichii::session
