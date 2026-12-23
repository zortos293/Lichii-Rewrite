#include <sys/mman.h>

namespace lichii::os::memory {

int OpenSection() {
    return memfd_create("lichii", MFD_CLOEXEC);
}

} // namespace lichii::os::memory
