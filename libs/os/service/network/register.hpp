#pragma once

#include "os/service/family.hpp"

namespace lichii::os::service::network {

void Register(ServiceRegistry& registry);
void RegisterBsd(ServiceRegistry& registry);

} // namespace lichii::os::service::network
