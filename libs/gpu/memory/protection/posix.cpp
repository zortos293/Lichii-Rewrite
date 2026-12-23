#include "gpu/memory/protection/page.hpp"

#include <sys/mman.h>
#include <unistd.h>

namespace lichii::gpu::memory {

std::size_t NativePageSize() noexcept {
    return static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
}

bool SetWritable(std::byte* page, std::size_t size, bool writable) noexcept {
    return mprotect(page, size, writable ? PROT_READ | PROT_WRITE : PROT_READ) == 0;
}

} // namespace lichii::gpu::memory
