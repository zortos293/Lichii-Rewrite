#pragma once

#include "os/service/family.hpp"

namespace lichii::os::service::aoc {

void Register(ServiceRegistry& registry, std::vector<i32> mounted = {});

} // namespace lichii::os::service::aoc
