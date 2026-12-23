#include "host/audio/output.hpp"

#include <algorithm>

#include <catch2/catch_test_macros.hpp>

namespace lichii::host::audio {

TEST_CASE("an undrained audio queue rejects whole blocks and keeps FIFO order across wraps") {
    Queue queue;
    Block block;
    REQUIRE_FALSE(queue.Pop(block));
    for (u32 round = 0; round < 10; ++round) {
        for (u32 i = 0; i < Queue::kCapacity; ++i) {
            block.fill(static_cast<i16>(i + round));
            REQUIRE(queue.Push(block));
        }
        block.fill(-1);
        REQUIRE_FALSE(queue.Push(block));
        CHECK(queue.Dropped() == round + 1);
        for (u32 i = 0; i < Queue::kCapacity; ++i) {
            REQUIRE(queue.Pop(block));
            CHECK(std::ranges::all_of(block, [=](i16 s) { return s == static_cast<i16>(i + round); }));
        }
        REQUIRE_FALSE(queue.Pop(block));
    }
}

TEST_CASE("output gain, mono and mute apply at consumption without retaining muted samples") {
    Queue queue;
    Block block{24000, -20000, 42, 120};
    for (int i = 0; i < 3; ++i) {
        REQUIRE(queue.Push(block));
    }
    queue.Set({200, false});
    REQUIRE(queue.Pop(block));
    CHECK(block[0] == 32767);
    CHECK(block[1] == -32768);
    CHECK(block[2] == 84);
    CHECK(block[3] == 240);
    queue.Set({50, true});
    REQUIRE(queue.Pop(block));
    CHECK(block[0] == 1000);
    CHECK(block[1] == 1000);
    queue.Set({0, false});
    REQUIRE(queue.Pop(block));
    CHECK(block == Block{});
    queue.Set({100, false});
    CHECK_FALSE(queue.Pop(block));
}

} // namespace lichii::host::audio
