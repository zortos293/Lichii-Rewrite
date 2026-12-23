#include <algorithm>
#include <array>

#include <catch2/catch_test_macros.hpp>

#include "cpu/core/process.hpp"
#include "cpu/testing/a64.hpp"
#include "cpu/testing/guest.hpp"

namespace lichii::test {

TEST_CASE("Guest loads, stores and atomics cannot reach host memory on either side of the arena", "[cpu]") {
    using namespace a64;
    constexpr u64 kCode = 0x800'0000;
    constexpr i64 kDistance = 0x40000;
    constexpr u64 kSize = 0x20000;
    constexpr u64 kValue = 0x12345678;
    GuestMemory memory;
    memory.Commit(kCode, 0x4000);
    // Scalar, register offset, pair, vector at maximum displacement, exclusive, LSE, DC ZVA.
    memory.Write(kCode,
                 {Load(1, 0), Store(3, 0), 0xf8696802, 0xf8296803, 0xa95f9805, 0xa91f9003, 0x3dfffc00,
                  0x3dbffc04, LoadExclusive(7, 8), StoreExclusive(10, 3, 8), 0xf823016c, 0xd50b742d, Svc(0)});
    const std::array entries{kCode};
    const std::array modules{cpu::CodeImage{kCode, 0x4000, entries}};
    auto result =
        cpu::RecompiledProcess::Create({cpu::Model::CortexA78C, cpu::Isa::A64, memory.arena(), modules});
    REQUIRE(result);
    SECTION("JIT") {}
    SECTION("Ahead of time") {
        REQUIRE((*result)->CompileAhead());
    }
    for (const i64 outside : {-kDistance, static_cast<i64>(GuestMemory::kSize) + kDistance}) {
        const u64 address = static_cast<u64>(outside);
        const u64 inside = address & (GuestMemory::kSize - 1);
        memory.Commit(outside, kSize);
        memory.Commit(static_cast<i64>(inside), kSize);
        std::memset(memory.Host(outside), 0xAB, kSize);
        std::memset(memory.Host(static_cast<i64>(inside)), 0x01, kSize);
        ScriptedHost host;
        cpu::Registers r{.pc = kCode};
        r.x[0] = address;
        r.x[3] = kValue;
        r.x[8] = address + 16;
        r.x[9] = 8;
        r.x[11] = address + 32;
        r.x[13] = address + 64;
        r.v[4].low = kValue;
        (*result)->NewThread(host)->Run(r);
        REQUIRE_FALSE(host.exception);
        for (const unsigned reg : {1U, 2U, 5U, 7U, 12U})
            CHECK(r.x[reg] == 0x0101010101010101);
        CHECK(r.v[0].high == 0x0101010101010101);
        CHECK(r.x[10] == 0);
        for (const unsigned offset : {0U, 8U, 16U, 504U, 65520U})
            CHECK(memory.Read(inside + offset) == kValue);
        CHECK(memory.Read(inside + 32) == 0x0101010101010101 + kValue);
        CHECK(memory.Read(inside + 64) == 0);
        const std::span host_bytes(memory.Host(outside), kSize);
        CHECK(std::ranges::all_of(host_bytes, [](std::byte b) { return b == std::byte{0xAB}; }));
    }
}
} // namespace lichii::test
