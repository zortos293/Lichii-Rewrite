#include "os/kernel/memory/memory.hpp"

#include <cstdio>
#include <fstream>
#include <string>

#include <catch2/catch_test_macros.hpp>

namespace lichii::os::memory {
namespace {

std::string Protection(const u8* pointer) {
    const auto address = reinterpret_cast<std::uintptr_t>(pointer);
    std::ifstream maps{"/proc/self/maps"};
    std::string line;
    while (std::getline(maps, line)) {
        unsigned long begin, end;
        char flags[5];
        if (std::sscanf(line.c_str(), "%lx-%lx %4s", &begin, &end, flags) == 3 && begin <= address &&
            address < end) {
            return {flags, 3};
        }
    }
    return {};
}

TEST_CASE("Linux VM permissions cover both guards, and guest text is never host-executable") {
    auto arena = Arena::Create(32);
    REQUIRE(arena);
    const auto page = arena->HostPage();
    const auto size = arena->Size();
    const auto* base = arena->Base();
    REQUIRE(arena->Map(0, page, MemoryType::Code, MemoryPermission::ReadExecute).Ok());
    REQUIRE(arena->Map(size - page, page, MemoryType::Normal, MemoryPermission::ReadWrite).Ok());
    for (u64 offset = 0; offset < kGuard; offset += page) {
        CHECK(Protection(base - kGuard + offset) == "---");
        CHECK(Protection(base + size + offset) == "---");
    }
    CHECK(Protection(base) == "r--");
    CHECK(Protection(base + size - 1) == "rw-");
    REQUIRE(arena->Protect(size - page, page, MemoryPermission::None).Ok());
    CHECK(Protection(base + size - 1) == "---");
    REQUIRE(arena->Unmap(0, page).Ok());
    CHECK(Protection(base) == "---");
}

} // namespace
} // namespace lichii::os::memory
