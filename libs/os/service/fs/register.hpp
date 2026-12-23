#pragma once

#include "os/fs/vfs/volume.hpp"
#include "os/service/family.hpp"

namespace lichii::os::service::fs {

struct Mounts {
    std::shared_ptr<os::fs::vfs::Volume> sd{};
    std::filesystem::path save_root{};
    std::array<u8, 16> user{};
    std::shared_ptr<const std::vector<u8>> romfs{};
};

void Register(ServiceRegistry& registry, Mounts mounts = {});

} // namespace lichii::os::service::fs
