#include <sys/mman.h>
#include <unistd.h>

#include "base/assert.hpp"
#include "cpu/testing/guest.hpp"

namespace lichii::test {

std::byte* ReserveHostMemory(std::size_t size) {
    void* start = mmap(nullptr, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    LICHII_ASSERT(start != MAP_FAILED);
    return static_cast<std::byte*>(start);
}

void CommitHostMemory(std::byte* start, std::size_t size) {
    const auto page = static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
    const auto offset = reinterpret_cast<std::uintptr_t>(start) % page;
    LICHII_ASSERT(mprotect(start - offset, size + offset, PROT_READ | PROT_WRITE) == 0);
}

void ReleaseHostMemory(std::byte* start, std::size_t size) {
    munmap(start, size);
}

} // namespace lichii::test
