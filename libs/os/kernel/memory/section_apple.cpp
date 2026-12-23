#include <atomic>
#include <cstdio>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace lichii::os::memory {

int OpenSection() {
    static std::atomic<unsigned> sequence{};
    char name[32];
    std::snprintf(name, sizeof(name), "/lichii-%x-%x", static_cast<unsigned>(getpid()), ++sequence);
    const int fd = shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd >= 0) {
        shm_unlink(name);
    }
    return fd;
}

} // namespace lichii::os::memory
