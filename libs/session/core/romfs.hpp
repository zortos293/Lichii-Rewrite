#pragma once

#include "os/service/fs/register.hpp"
#include "session/core/headless.hpp"

namespace lichii::session::headless {

using Mount = std::expected<os::service::fs::RomFs, Fatal>;
using ContinueLoad = std::function<bool()>;

Mount MountRomFs(const RomFsInput& input, const ContinueLoad& progress);
Mount MountNroRomFs(std::shared_ptr<const std::vector<u8>> nro);
Mount SnapshotDirectory(const std::filesystem::path& root, const ContinueLoad& progress);

} // namespace lichii::session::headless
