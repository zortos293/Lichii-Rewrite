#include <chrono>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <thread>

#include "base/types.hpp"

namespace lichii {

bool WatchChildren() {
    return prctl(PR_SET_CHILD_SUBREAPER, 1) == 0;
}

bool Reaped(u32 pid) {
    using namespace std::chrono_literals;
    for (int i = 0; i < 200; ++i) {
        int status;
        if (waitpid(static_cast<pid_t>(pid), &status, WNOHANG) > 0) {
            return true;
        }
        std::this_thread::sleep_for(10ms);
    }
    return false;
}

} // namespace lichii
