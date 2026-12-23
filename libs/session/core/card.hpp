#pragma once

#include "os/service/fs/register.hpp"
#include "session/core/headless.hpp"
#include "session/core/journal.hpp"

namespace lichii::session::headless {

struct Card {
    static std::unique_ptr<Card> Prepare(std::string_view json);
    std::shared_ptr<os::service::ServiceRegistry> Services() const;
    bool Resume();
    std::optional<DebugReply> Report(bool amberlith) const;

    std::shared_ptr<os::fs::vfs::Volume> sd = os::fs::vfs::Volume::Card();

private:
    std::vector<u8> mode_;
    Journal journal_;
};

} // namespace lichii::session::headless
