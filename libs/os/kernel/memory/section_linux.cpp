#include <sys/mman.h>
#include <unistd.h>

#include "base/types.hpp"

namespace lichii::os::memory {

int OpenSection(u64 size) {
    const int fd = memfd_create("lichii", MFD_CLOEXEC);
    if (fd >= 0 && ftruncate(fd, static_cast<off_t>(size)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

} // namespace lichii::os::memory
