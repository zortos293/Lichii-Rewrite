#pragma once

#include "os/input/frame.hpp"
#include "os/service/family.hpp"

namespace lichii::os::service::hid {

void Register(ServiceRegistry& registry);
[[nodiscard]] input::Feed RegisterFeed(ServiceRegistry& registry);

} // namespace lichii::os::service::hid
