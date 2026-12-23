#include "gpu/memory/protection/page.hpp"

#include <windows.h>

namespace lichii::gpu::memory {

std::size_t NativePageSize() noexcept {
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    return info.dwPageSize;
}

bool SetWritable(std::byte* page, std::size_t size, bool writable) noexcept {
    DWORD previous{};
    return VirtualProtect(page, size, writable ? PAGE_READWRITE : PAGE_READONLY, &previous);
}

} // namespace lichii::gpu::memory
