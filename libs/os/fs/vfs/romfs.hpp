#pragma once

#include "os/fs/container/nup.hpp"

namespace lichii::os::fs::vfs {

container::Parsed<std::vector<u8>> BuildRomFs(const container::Nup& nup, u32 root);

} // namespace lichii::os::fs::vfs
