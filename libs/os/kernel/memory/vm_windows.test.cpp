#include "os/kernel/memory/memory.hpp"

#include <catch2/catch_test_macros.hpp>
#include <windows.h>

namespace lichii::os::memory {
namespace {

DWORD Protection(const u8* pointer) {
    MEMORY_BASIC_INFORMATION info{};
    REQUIRE(VirtualQuery(pointer, &info, sizeof(info)) == sizeof(info));
    REQUIRE(info.State != MEM_FREE);
    return info.State == MEM_RESERVE ? PAGE_NOACCESS : info.Protect;
}

TEST_CASE("Windows VM permissions cover both guards, and guest text is never host-executable") {
    auto arena = Arena::Create(32);
    REQUIRE(arena);
    const auto page = arena->HostPage();
    const auto size = arena->Size();
    const auto* base = arena->Base();
    REQUIRE(arena->Map(0, page, MemoryType::Code, MemoryPermission::ReadExecute).Ok());
    REQUIRE(arena->Map(size - page, page, MemoryType::Normal, MemoryPermission::ReadWrite).Ok());
    for (u64 offset = 0; offset < kGuard; offset += page) {
        CHECK(Protection(base - kGuard + offset) == PAGE_NOACCESS);
        CHECK(Protection(base + size + offset) == PAGE_NOACCESS);
    }
    CHECK(Protection(base) == PAGE_READONLY);
    CHECK(Protection(base + size - 1) == PAGE_READWRITE);
    REQUIRE(arena->Protect(size - page, page, MemoryPermission::None).Ok());
    CHECK(Protection(base + size - 1) == PAGE_NOACCESS);
    REQUIRE(arena->Unmap(0, page).Ok());
    CHECK(Protection(base) == PAGE_NOACCESS);
}

} // namespace
} // namespace lichii::os::memory
