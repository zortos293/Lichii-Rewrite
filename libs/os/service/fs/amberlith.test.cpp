// SPDX-FileCopyrightText: Copyright 2026 Amberlith contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from Amberlith 21c75b5ff574, source/tests/t_fs.c and source/fsref.h.
#include "os/service/fs/client.test.hpp"

#include <format>

namespace lichii::os::service::fs::test {
namespace {

constexpr u32 kMiB = 1024 * 1024;
constexpr u32 kBig = 64 * kMiB;
constexpr u32 kSmall = 4096;
constexpr auto kPathBig = "/amberlith/fs/big.bin";

u8 Pattern(u32 offset) {
    const auto word = ((offset >> 2) + 1u) * 2654435761u ^ 0x5EED1234u;
    return static_cast<u8>(word >> ((offset & 3) * 8));
}

u8 SmallByte(u32 index, u32 offset) {
    return static_cast<u8>(index * 31u + offset * 7u + 1u);
}

TEST_CASE("Amberlith fs: 13 specification checks over plain IPC with synthetic guest requests") {
    Client client;
    const auto sd = client.Object(client.proxy, Request(18));
    for (const auto path : {"/amberlith", "/amberlith/fs", "/amberlith/fs/small"}) {
        client.Send(sd, Request(2).Path(path));
    }
    client.Create(sd, kPathBig, kBig);
    const auto writer = client.Open(sd, kPathBig, 2);
    for (u32 offset = 0; offset < kBig; offset += kMiB) {
        for (u32 j = 0; j < kMiB; ++j) {
            client.buffer[j] = Pattern(offset + j);
        }
        client.Write(writer, offset, kMiB);
    }
    client.Send(writer, Request(2));
    client.Close(writer);
    const auto small_path = [](u32 index) { return std::format("/amberlith/fs/small/{:03}.bin", index); };
    for (u32 i = 0; i < 256; ++i) {
        const auto name = small_path(i);
        client.Create(sd, name, kSmall);
        const auto file = client.Open(sd, name, 2);
        for (u32 j = 0; j < kSmall; ++j) {
            client.buffer[j] = SmallByte(i, j);
        }
        client.Write(file, 0, kSmall);
        client.Close(file);
    }
    const auto big = client.Open(sd, kPathBig, 1);
    REQUIRE(client.Number(big, Request(4)) == kBig);
    u32 calls = 0;
    u64 total = 0;
    const auto read = [&](u32 offset, u32 size) {
        const auto expected = std::min(kBig - offset, size);
        std::ranges::fill(client.buffer.first(size), 0xCC);
        REQUIRE(client.Read(big, offset, size) == expected);
        for (u32 i = 0; i < expected; ++i) {
            if (client.buffer[i] != Pattern(offset + i)) {
                FAIL("wrong byte at " << offset + i);
            }
        }
        if (expected < size) {
            REQUIRE(client.buffer[expected] == 0xCC);
        }
        ++calls;
        total += expected;
    };
    for (const auto block : {512u, kSmall, 65536u, kMiB, 16 * kMiB}) {
        const auto end = block == 512 ? 4 * kMiB : block == kSmall ? 16 * kMiB : kBig;
        for (u32 offset = 0; offset < end; offset += block) {
            read(offset, block);
        }
    }
    for (const bool aligned : {true, false}) {
        u32 state = aligned ? 1 : 2;
        for (u32 i = 0; i < 4096; ++i) {
            state = state * 1664525u + 1013904223u;
            const u32 offset = state % (kBig - kSmall);
            read(aligned ? offset & ~(kSmall - 1u) : offset | 1u, kSmall);
        }
    }
    for (u32 offset = kBig; offset; offset -= 65536) {
        read(offset - 65536, 65536);
    }
    for (u32 i = 0; i < 4096; ++i) {
        read(12345 * kSmall, kSmall);
    }
    for (u32 i = 0; i < 256; ++i) {
        const auto file = client.Open(sd, small_path(i), 1);
        REQUIRE(client.Read(file, 0, kSmall) == kSmall);
        for (u32 j = 0; j < kSmall; ++j) {
            if (client.buffer[j] != SmallByte(i, j)) {
                FAIL("wrong byte in small file " << i << " at " << j);
            }
        }
        client.Close(file);
        ++calls;
        total += kSmall;
    }
    read(kBig - 100, kSmall);
    read(kBig, kSmall);
    read(4096, 0);
    CHECK(calls == 26951);
    CHECK(total == 325 * kMiB + 100);
    client.Close(big);
    client.Close(sd);
}

} // namespace
} // namespace lichii::os::service::fs::test
