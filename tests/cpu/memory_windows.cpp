#include <windows.h>

#include "base/assert.hpp"
#include "cpu/testing/guest.hpp"

namespace lichii::test {

std::byte* ReserveHostMemory(std::size_t size) {
    void* start = VirtualAlloc(nullptr, size, MEM_RESERVE, PAGE_NOACCESS);
    LICHII_ASSERT(start != nullptr);
    return static_cast<std::byte*>(start);
}

void CommitHostMemory(std::byte* start, std::size_t size) {
    LICHII_ASSERT(VirtualAlloc(start, size, MEM_COMMIT, PAGE_READWRITE) != nullptr);
}

void ReleaseHostMemory(std::byte* start, std::size_t) {
    VirtualFree(start, 0, MEM_RELEASE);
}

} // namespace lichii::test
