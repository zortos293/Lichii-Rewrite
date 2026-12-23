#include <atomic>
#include <cstdio>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include "base/types.hpp"

namespace lichii::os::memory {

int OpenSection(u64 size) {
    static std::atomic<unsigned> sequence{};
    char name[32];
    std::snprintf(name, sizeof(name), "/lichii-%x-%x", static_cast<unsigned>(getpid()), ++sequence);
    const int fd = shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd >= 0) {
        shm_unlink(name);
        if (ftruncate(fd, static_cast<off_t>(size)) != 0) {
            close(fd);
            return -1;
        }
    }
    return fd;
}

} // namespace lichii::os::memory
