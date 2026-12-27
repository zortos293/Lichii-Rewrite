#pragma once

#include "os/service/family.hpp"

namespace lichii::os::service::nv {

void Register(ServiceRegistry& registry);
std::shared_ptr<Directory> Maps(ServiceRegistry& registry);
std::optional<u64> Resolve(Directory& maps, Process& client, u32 id, u32 offset, u32 size);
std::vector<std::byte> Snapshot(Directory& maps, Process& client, u32 id, u32 offset, u32 size);

} // namespace lichii::os::service::nv
