#pragma once

#include "os/applet/foreground.hpp"
#include "os/service/family.hpp"

namespace lichii::os::service::am {

void Register(ServiceRegistry& registry, std::shared_ptr<applet::Frontend> frontend = {});

} // namespace lichii::os::service::am
