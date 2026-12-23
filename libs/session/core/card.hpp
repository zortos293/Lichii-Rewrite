#pragma once

#include "os/service/fs/register.hpp"
#include "session/core/headless.hpp"

namespace lichii::session::headless {

struct Card {
    static std::unique_ptr<Card> Prepare(std::string_view json);
    std::optional<DebugReply> Report() const;

    std::shared_ptr<os::fs::vfs::Volume> sd = os::fs::vfs::Volume::Card();
    std::shared_ptr<os::service::ServiceRegistry> services = std::make_shared<os::service::ServiceRegistry>();
};

} // namespace lichii::session::headless
