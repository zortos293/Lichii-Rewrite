// SPDX-FileCopyrightText: Copyright 2026 Amberlith contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "os/service/audio/client.test.hpp"

#include <cmath>

#include "os/kernel/kernel.results.hpp"

namespace lichii::os::service::audio::test {
namespace {

constexpr u32 kHalf = std::bit_cast<u32>(0.5f);
constexpr u32 kOne = std::bit_cast<u32>(1.f);

TEST_CASE_METHOD(Client, "audout holds stopped buffers, starts once and returns tags in order") {
    const auto manager = Open("audout:u");
    REQUIRE(Call(manager, {.command = 2, .receive = {{}}, .list = {kOut, 256}})[8] == 1);
    const auto name = arena->Read<Name>(kOut).value();
    REQUIRE(std::memcmp(name.bytes.data(), "DeviceOut", 10) == 0);
    const Request open{3, {48000, 2, 0, 0}, true, {kCurrentProcess}, {{kIn, 256}}, {{}}, {{kOut, 256}}};
    REQUIRE(arena->Write(kIn, u8{'X'}));
    Call(manager, open, errors::kNotFound);
    REQUIRE(arena->Write(kIn, u8{0}));
    const auto result = Call(manager, open);
    const Handle out{result[3]};
    REQUIRE(result[8] == 48000);
    REQUIRE(result[9] == 2);
    REQUIRE(result[10] == 2);
    REQUIRE(result[11] == 1);
    REQUIRE(Call(out, {13})[8] == kOne);
    Call(out, {12, {kHalf}});
    REQUIRE(Call(out, {13})[8] == kHalf);
    const auto event = EventFor(out, 4);
    for (u32 i : {1u, 2u}) {
        REQUIRE(arena->Write(kIn, nn::audio::AudioOutBuffer{0, kPool + 4096 * i, 4096, 4096, 0}));
        Call(out, {.command = 7, .data = {i, 0}, .pointers = {{kIn, 40}}, .send = {{}}});
    }
    mixer->Tick();
    REQUIRE(blocks == 0);
    REQUIRE(Call(out, {9})[8] == 2);
    REQUIRE(Call(out, {6, {1, 0}})[8] == 1);
    REQUIRE(Call(out, {6, {3, 0}})[8] == 0);
    const Request release{.command = 8, .receive = {{kOut, 16}}};
    REQUIRE(Call(out, release)[8] == 0);
    REQUIRE(Call(out, {11})[8] == 0);
    REQUIRE(Call(out, {9})[8] == 2);
    Call(out, {1});
    REQUIRE(Call(out, {0})[8] == 0);
    Call(out, {1}, errors::kOperationFailed);
    Call(out, {2});
    REQUIRE(event->IsSignaled());
    REQUIRE(Call(out, {0})[8] == 1);
    REQUIRE(Call(out, release)[8] == 2);
    REQUIRE(arena->Read<u64>(kOut) == 1);
    REQUIRE(arena->Read<u64>(kOut + 8) == 2);
    REQUIRE(Call(out, {9})[8] == 0);
    REQUIRE_FALSE(event->IsSignaled());
}

TEST_CASE_METHOD(Client, "audout mixes exactly 240 stereo frames per tick from pinned guest PCM") {
    auto out =
        Object(Open("audout:u"), {1, {0, 0, 0, 0}, true, {kCurrentProcess}, {}, {{kIn, 256}}, {{kOut, 256}}});
    auto event = EventFor(out, 4);
    const Request append{.command = 3, .data = {42, 0}, .send = {{kIn, 40}}};
    REQUIRE(arena->Write(kIn, nn::audio::AudioOutBuffer{0, UINT64_MAX, 4096, 964, 4}));
    Call(out, append, errors::kInsufficientBuffer);
    REQUIRE(arena->Write(kIn, nn::audio::AudioOutBuffer{0, kPool, 4096, 964, 4}));
    REQUIRE(arena->Write(kPool + 4, std::array<i16, 2>{2048, -4096}));
    REQUIRE(arena->Write(kPool + 964, std::array<i16, 2>{-128, 1024}));
    Call(out, append);
    Call(out, {12, {kHalf}});
    Call(out, {1});
    mixer->Tick();
    REQUIRE(pcm[0] == 1024);
    REQUIRE(pcm[1] == -2048);
    REQUIRE(Call(out, {10})[8] == 240);
    REQUIRE_FALSE(event->IsSignaled());
    mixer->Tick();
    REQUIRE(pcm[0] == -64);
    REQUIRE(pcm[1] == 512);
    REQUIRE(pcm[2] == 0);
    REQUIRE(Call(out, {10})[8] == 241);
    REQUIRE(event->IsSignaled());
    REQUIRE(Call(out, {.command = 5, .receive = {{kOut, 8}}})[8] == 1);
    REQUIRE(arena->Read<u64>(kOut) == 42);
}

TEST_CASE_METHOD(Client, "audin advertises no microphones and auddev controls the virtual speaker") {
    auto manager = Open("audin:u");
    for (u32 command : {0u, 2u, 4u}) {
        REQUIRE(Call(manager, {.command = command, .receive = {{kOut, 256}}})[8] == 0);
    }
    Call(manager, {1, {0, 0, 0, 0}, true, {kCurrentProcess}, {}, {{kIn, 256}}, {{kOut, 256}}},
         errors::kNotFound);
    const auto device = Object(Open("audren:u"), {2, {0, 0}});
    REQUIRE(Call(device, {.command = 6, .receive = {{kOut, 256}}})[8] == 1);
    Call(device, {.command = 10, .receive = {{kIn, 256}}});
    REQUIRE(arena->Read<Name>(kOut) == arena->Read<Name>(kIn));
    REQUIRE(Call(device, {.command = 8, .pointers = {{kIn, 256}}, .send = {{}}})[8] == kOne);
    Call(device, {.command = 7, .data = {kHalf}, .pointers = {{kIn, 256}}, .send = {{}}});
    REQUIRE(Call(device, {.command = 2, .send = {{kIn, 256}}})[8] == kHalf);
    REQUIRE(mixer->volume.load() == 0.5f);
}

TEST_CASE_METHOD(Client, "renderer parameters, settings and state survive manager close") {
    auto renderer = Renderer(4, 24, 0, 1, 1, 2);
    REQUIRE(Call(renderer, {0})[8] == 48000);
    REQUIRE(Call(renderer, {1})[8] == 240);
    REQUIRE(Call(renderer, {2})[8] == 2);
    REQUIRE(Call(renderer, {9})[8] == 100);
    Call(renderer, {8, {70}});
    REQUIRE(Call(renderer, {9})[8] == 70);
    REQUIRE(Call(renderer, {13})[8] == kOne);
    Call(renderer, {12, {kHalf}});
    REQUIRE(Call(renderer, {13})[8] == kHalf);
    REQUIRE(Call(renderer, {3})[8] == 1);
    Call(renderer, {5});
    REQUIRE(Call(renderer, {3})[8] == 0);
    Call(renderer, {6});
    REQUIRE(Call(renderer, {3})[8] == 1);
    Call(renderer, {11}, errors::kNotSupported);
}

TEST_CASE_METHOD(Client, "invalid work sizes, unsupported commands and unknown releases do not open audio") {
    const auto manager = Open("audren:u");
    std::vector<u32> p{48000, 240, 2, 0, 24, 1, 0, 0, 0, 0, 0, 0, 0};
    Call(manager, {1, p}, errors::kInvalidRevision);
    p.back() = 0x34564552;
    p[9] = 1;
    Call(manager, {1, p}, errors::kNotSupported);
    p[9] = 0;
    const u32 size = Call(manager, {1, p})[8];
    p.insert(p.end(), {0, size, 0, 0, 0});
    Call(manager, {0, p, true, {Work(size - 1), kCurrentProcess}}, errors::kInsufficientBuffer);
    const auto opus = Open("hwopus");
    Call(opus, {1, {44100, 2}}, result::codec::kInvalidOpusSampleRate);
    Call(opus, {1, {48000, 3}}, result::codec::kInvalidOpusChannelCount);
    Call(opus, {0, {48000, 2, 1}, false, {Work(4096)}}, result::codec::kBadArgument);
    runtime = ipc::Runtime{{.missing = ipc::MissingCommands::Succeed}};
    Call(opus, {999}, result::sf::kUnknownMethodId);
    Call(manager, {999}, result::sf::kUnknownMethodId);
}

TEST_CASE("a real-time renderer signals the guest without polling RequestUpdate") {
    using namespace std::chrono;
    Client client(dsp::Clock::Realtime);
    const auto renderer = client.Renderer(4, 24, 0, 1, 1, 2);
    auto event = client.EventFor(renderer, 7);
    REQUIRE_FALSE(event->IsSignaled());
    client.Call(renderer, {5});
    const auto start = steady_clock::now();
    for (int i = 0; i < 20; ++i) {
        while (!event->IsSignaled() && steady_clock::now() - start < seconds(3)) {
            std::this_thread::sleep_for(milliseconds(1));
        }
        REQUIRE(event->Reset());
    }
    const auto elapsed = duration_cast<milliseconds>(steady_clock::now() - start);
    CAPTURE(elapsed.count());
    REQUIRE(elapsed >= milliseconds(90));
    client.Call(renderer, {6});
}

TEST_CASE_METHOD(Client, "hwopus shares a 24 decoder budget across managers and decodes stereo silence") {
    const auto manager = Open("hwopus");
    const auto size = Call(manager, {1, {48000, 2}})[8];
    REQUIRE(size > 0);
    auto open = [&](u32 index) { return Request{0, {48000, 2, size}, false, {Work(size, index * size)}}; };
    const auto decoder = Object(manager, open(0));
    const std::array<u8, 11> packet{0, 0, 0, 3, 0, 0, 0, 0, 0xf8, 0xff, 0xfe};
    REQUIRE(arena->Write(kIn, packet));
    std::array<i16, 1921> initial;
    initial.fill(123);
    REQUIRE(arena->Write(kOut, initial));
    const Request decode{.command = 6, .data = {0}, .send = {{kIn, 11}}, .receive = {{kOut, 3840}}};
    const auto reply = Call(decoder, decode);
    REQUIRE(reply[8] == packet.size());
    REQUIRE(reply[9] == 960);
    const auto samples = arena->Read<decltype(initial)>(kOut).value();
    REQUIRE(std::all_of(samples.begin(), samples.end() - 1, [](i16 n) { return !n; }));
    REQUIRE(samples.back() == 123);
    REQUIRE(arena->Write(kIn, UINT32_MAX));
    Call(decoder, decode, result::codec::kLibOpusInvalidPacket);
    for (u32 i = 1; i < 24; ++i) {
        Object(manager, open(i));
    }
    const auto another = Open("hwopus");
    const auto retry = open(24);
    Call(another, retry, result::codec::kOutOfOpusDecoders);
    REQUIRE(process->Handles().Close(decoder));
    Object(another, retry);
}

TEST_CASE_METHOD(Client, "hwopus decodes a synthetic one kHz mono tone and resets prediction") {
    constexpr std::array<u8, 68> packet{0,   0,   0,   60,  0,   0,   0,   0,   72,  132, 85,  25,  57,  242,
                                        6,   22,  140, 10,  60,  7,   145, 170, 240, 60,  111, 78,  87,  230,
                                        43,  192, 169, 174, 159, 82,  179, 212, 227, 59,  27,  120, 231, 8,
                                        19,  93,  124, 150, 12,  43,  184, 152, 124, 188, 73,  216, 165, 117,
                                        200, 30,  144, 252, 75,  113, 48,  63,  83,  0,   221, 34};
    const auto manager = Open("hwopus");
    const auto size = Call(manager, {1, {16000, 1}})[8];
    const auto decoder = Object(manager, {0, {16000, 1, size}, false, {Work(size)}});
    REQUIRE(arena->Write(kIn, packet));
    const Request decode{.command = 8, .data = {1}, .send = {{kIn, 68}}, .receive = {{kOut, 640}}};
    REQUIRE(Call(decoder, decode)[9] == 320);
    auto first = arena->Read<std::array<i16, 320>>(kOut).value();
    double power = 0, correlation = 0;
    for (u32 i = 160; i < 320; ++i) {
        power += first[i] * first[i];
        correlation += first[i] * first[i - 16];
    }
    REQUIRE(power > 1.e9);
    REQUIRE(correlation / power > 0.8);
    Call(decoder, decode);
    REQUIRE(arena->Read<decltype(first)>(kOut) == first);
}

} // namespace
} // namespace lichii::os::service::audio::test
