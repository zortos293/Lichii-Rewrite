#include <csignal>

#include "base/types.hpp"

namespace lichii {

bool Kill(u32 pid) {
    return kill(static_cast<pid_t>(pid), SIGKILL) == 0;
}

} // namespace lichii
