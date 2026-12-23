#pragma once

#include "os/service/family.hpp"

namespace lichii::os::service::time {

using TickSource = std::function<std::chrono::nanoseconds()>;
void Register(
    ServiceRegistry& registry, TickSource ticks = [] {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch());
    });

} // namespace lichii::os::service::time
