#include <cerrno>
#include <chrono>
#include <csignal>
#include <thread>

#include "base/types.hpp"

namespace lichii {

bool WatchChildren() {
    return true;
}

bool Reaped(u32 pid) {
    using namespace std::chrono_literals;
    for (int i = 0; i < 200; ++i) {
        if (kill(static_cast<pid_t>(pid), 0) == -1 && errno == ESRCH) {
            return true;
        }
        std::this_thread::sleep_for(10ms);
    }
    return false;
}

} // namespace lichii
