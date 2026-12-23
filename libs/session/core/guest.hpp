#pragma once

#include <chrono>
#include <memory>
#include <optional>

#include "session/message.hpp"

namespace lichii::os::service {
class ServiceRegistry;
}

namespace lichii::session {

class Guest {
public:
    Guest();
    ~Guest();

    std::optional<Fatal> Start(const Boot& boot, std::shared_ptr<os::service::ServiceRegistry> services);
    bool WaitUntil(std::chrono::steady_clock::time_point deadline);
    void Stop();
    std::optional<Fatal> Join();
    SessionSnapshot Snapshot() const;

private:
    struct Run;
    std::unique_ptr<Run> run_;
    SessionSnapshot snapshot_{};
    std::optional<Fatal> failure_;
};

} // namespace lichii::session
