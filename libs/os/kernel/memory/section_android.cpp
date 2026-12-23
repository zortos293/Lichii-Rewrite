#include <android/sharedmem.h>

#include "base/types.hpp"

namespace lichii::os::memory {

int OpenSection(u64 size) {
    return ASharedMemory_create("lichii", size);
}

} // namespace lichii::os::memory
