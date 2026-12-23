#pragma once

#include "os/service/family.hpp"

namespace lichii::os::service::acc {

void Register(ServiceRegistry& registry, bool switch_locked = false);

} // namespace lichii::os::service::acc
