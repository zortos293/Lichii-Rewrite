// SPDX-FileCopyrightText: Copyright 2026 Amberlith contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "os/service/audio/client.test.hpp"

#include <cmath>
#include <numbers>

#include "os/audio/wire.hpp"

namespace lichii::os::service::audio::test {
namespace {

using namespace dsp::wire;
constexpr u32 kLeft = kPool;
constexpr u32 kRight = kPool + 0x20000;
constexpr u32 kSend = kPool + 0x40000;
constexpr u32 kReceive = kPool + 0x60000;
constexpr u32 kCircular = kPool + 0x80000;
constexpr u32 kSamples = 40 * 240;
constexpr u32 kRing = kSamples * 2;
constexpr u32 kStatus = kOut + 0x40 + 34 * 0x10;

struct Update {
    UpdateHeader header;
    BehaviourIn behaviour;
    PoolIn pools[34];
    ResourceIn resources[8];
    VoiceIn voices[8];
    EffectIn effects[2];
    MixIn mixes[2];
    SinkIn sinks[3];
    PerformanceIn performance;
};
static_assert(sizeof(Update) ==
              0x40 + 0x10 + 34 * 0x20 + 8 * (0x70 + 0x170) + 2 * 0xc0 + 2 * 0x930 + 3 * 0x140 + 0x10);

struct Fixture : Client {
    explicit Fixture(u32 version = 4)
        : renderer(Renderer(version, 8, 2, 3, 2, 6)), event(EventFor(renderer, 7)) {
        auto& h = in.header;
        h.revision = in.behaviour.revision = 0x30564552 + (version << 24);
        h.behaviour_size = sizeof(in.behaviour);
        h.pool_size = sizeof(in.pools);
        h.voice_size = sizeof(in.voices);
        h.resource_size = sizeof(in.resources);
        h.effect_size = sizeof(in.effects);
        h.mix_size = sizeof(in.mixes);
        h.sink_size = sizeof(in.sinks);
        h.performance_size = sizeof(in.performance);
        h.total_size = sizeof(in);
        for (auto& pool : in.pools) {
            pool.state = 6;
        }
        in.pools[0] = {kPool, 0x100000, 4, 0, {}};
        for (u32 i = 0; i < 8; ++i) {
            in.voices[i].id = i;
            in.resources[i].id = i;
        }
        for (i32 i = 0; i < 2; ++i) {
            auto& m = in.mixes[i];
            m.in_use = 1;
            m.mix_id = i;
            m.sample_rate = 48000;
            m.buffer_count = i ? 4 : 2;
            m.volume = 1;
            m.destination = i ? 0 : 0x7fffffff;
            m.splitter = UINT32_MAX;
        }
        in.effects[0].type = 7;
        in.effects[0].mix_id = 1;
        in.effects[0].is_new = 1;
        auto& aux = in.effects[1];
        aux.type = 2;
        aux.mix_id = 1;
        aux.process_order = 1;
        aux.enabled = 1;
        AuxSpecific a{};
        a.inputs[1] = 1;
        a.outputs[0] = 2;
        a.outputs[1] = 3;
        a.count = a.count_limit = 2;
        a.count_max = kRing;
        a.sample_rate = 48000;
        a.send_info = kSend;
        a.send = kSend + 0x80;
        a.return_info = kReceive;
        a.return_ = kReceive + 0x80;
        a.sample_size = 4;
        a.sample_count = a.mix_sample_count = 240;
        std::memcpy(aux.specific, &a, sizeof(a));
        auto& device = in.sinks[0];
        device.type = 1;
        device.in_use = 1;
        DeviceSpecific d{};
        std::memcpy(d.name, "MainAudioOut", 13);
        d.input_count = 2;
        d.inputs[1] = 1;
        std::memcpy(device.specific, &d, sizeof(d));
        auto& ring = in.sinks[2];
        ring.type = 2;
        CircularSpecific c{};
        c.address = kCircular;
        c.size = kRing * 2;
        c.sample_count = 240;
        c.format = 2;
        c.input_count = 2;
        c.inputs[1] = 1;
        std::memcpy(ring.specific, &c, sizeof(c));
    }

    void Tone(u32 channel, u32 mix, u32 rate, double hz, double level, u8 quality) {
        const u32 address = channel ? kRight : kLeft;
        std::array<i16, 48000> data{};
        for (u32 n = 0; n < data.size(); ++n) {
            data[n] =
                static_cast<i16>(std::round(32768 * level * std::sin(2 * std::numbers::pi * hz * n / rate)));
        }
        REQUIRE(arena->Write(address, data));
        auto& v = in.voices[channel];
        v.in_use = v.is_new = 1;
        v.format = 2;
        v.sample_rate = rate;
        v.channel_count = v.wave_buffer_count = 1;
        v.volume = v.pitch = 1;
        v.quality = quality;
        v.mix_id = mix;
        v.splitter_id = UINT32_MAX;
        v.resources[0] = channel;
        for (auto& w : v.wave_buffers) {
            w.sent = 1;
        }
        auto& w = v.wave_buffers[0];
        w.address = address;
        w.size = sizeof(data);
        w.end = w.loop_end = 48000;
        w.sent = 0;
        w.loop = 1;
        w.loop_count = -1;
        in.resources[channel].in_use = 1;
        in.resources[channel].volumes[channel] = 1;
    }

    void Submit(Result expected = kSuccess) {
        REQUIRE(arena->Write(kIn, in));
        Call(renderer,
             {.command = 10, .pointers = {{}}, .send = {{kIn, sizeof(in)}}, .receive = {{kOut, 0x440}, {}}},
             expected);
        if (expected.Ok()) {
            REQUIRE_FALSE(event->IsSignaled());
            const u32 transition = arena->Read<u32>(kOut + 0x40).value();
            REQUIRE(transition == (in.pools[0].state == 4 ? 5u : in.pools[0].state == 2 ? 3u : 0u));
            if (transition) {
                in.pools[0].state = transition;
            }
            for (auto& v : in.voices) {
                v.is_new = 0;
                for (auto& w : v.wave_buffers) {
                    w.sent = 1;
                }
            }
            in.effects[0].is_new = 0;
        }
    }

    void Start() {
        Submit();
        Call(renderer, {5});
    }
    void Advance() {
        Submit();
        mixer->Tick();
        REQUIRE(event->IsSignaled());
    }
    template <class T>
    double Level(u32 address, u32 channel, double hz) {
        const auto data = arena->Read<std::array<T, kRing>>(address).value();
        double re = 0, im = 0;
        for (u32 n = 0; n < kSamples; ++n) {
            const auto sample = data[(n / 240 * 2 + channel) * 240 + n % 240];
            const double phase = 2 * std::numbers::pi * hz * n / 48000;
            re += sample * std::cos(phase);
            im += sample * std::sin(phase);
        }
        return 2 * std::hypot(re, im) / (32768 * kSamples);
    }
    double Capture(u32 rate, double hz, double amplitude, u8 quality) {
        Tone(0, 1, rate, hz, amplitude, quality);
        for (int i = 0; i < 100; ++i) {
            Advance();
        }
        REQUIRE(arena->Read<u64>(kStatus) == 99 * rate / 200);
        REQUIRE(std::ranges::all_of(pcm, [](i16 value) { return value == 0; }));
        const double level = Level<i32>(kSend + 0x80, 0, hz);
        in.voices[0].in_use = 0;
        Advance();
        return level;
    }

    Update in{};
    Handle renderer;
    Ref<Event> event;
};

TEST_CASE_METHOD(Fixture, "REV4 aux capture selects all six SRC tables and preserves unity-rate treble") {
    Start();
    const auto high = Capture(48000, 11000, 0.5, 1);
    const auto normal = Capture(48000, 11000, 0.5, 0);
    CAPTURE(high, normal);
    REQUIRE(std::abs(high - 0.5) < 0.01);
    REQUIRE(std::abs(normal - 0.5) < 0.01);
    REQUIRE(std::abs(normal / high - 1) < 0.02);
    struct Golden {
        u32 rate;
        double hz;
        u8 quality;
        double level;
    };
    for (auto [rate, hz, quality, level] : std::array<Golden, 6>{{{24000, 10000, 0, 0.3359},
                                                                  {60000, 15000, 0, 0.3850},
                                                                  {96000, 18000, 0, 0.3742},
                                                                  {24000, 10000, 1, 0.4023},
                                                                  {60000, 15000, 1, 0.4533},
                                                                  {96000, 18000, 1, 0.3693}}}) {
        const auto got = Capture(rate, hz, 0.5, quality);
        CAPTURE(rate, hz, quality, level, got);
        REQUIRE(std::abs(got / level - 1) < 0.03);
    }
}

TEST_CASE_METHOD(Fixture, "limiter before aux follows the threshold over detector rule") {
    Start();
    const auto off = Capture(48000, 1000, 0.25, 1);
    LimiterSpecific limit{};
    limit.inputs[1] = limit.outputs[1] = 1;
    limit.channel_count = limit.channel_count_max = 2;
    limit.sample_rate = 48000;
    limit.look_ahead_min = limit.look_ahead_max = 48;
    limit.input_gain = limit.output_gain = 1;
    limit.threshold = 0.1f;
    limit.attack = limit.release = 0.01f;
    limit.mode = 1;
    auto& effect = in.effects[0];
    effect.enabled = effect.is_new = 1;
    std::memcpy(effect.specific, &limit, sizeof(limit));
    const auto on = Capture(48000, 1000, 0.25, 1);
    CAPTURE(off, on);
    REQUIRE(std::abs(off / 0.25 - 1) < 0.01);
    REQUIRE(std::abs(on / 0.157 - 1) < 0.02);
}

TEST_CASE_METHOD(Fixture, "effect channel swaps preserve both original input samples") {
    Tone(0, 1, 48000, 1000, 0.25, 1);
    Tone(1, 1, 48000, 1600, 0.25, 1);
    in.voices[0].flags = in.voices[1].flags = 2;
    REQUIRE(arena->Write(kLeft, i16{100}));
    REQUIRE(arena->Write(kRight, i16{-200}));
    SECTION("aux sends both inputs before replacing them with returns") {
        AuxSpecific aux;
        std::memcpy(&aux, in.effects[1].specific, sizeof(aux));
        aux.outputs[0] = 1;
        aux.outputs[1] = 0;
        std::memcpy(in.effects[1].specific, &aux, sizeof(aux));
        Start();
        mixer->Tick();
        REQUIRE(arena->Read<i32>(kSend + 0x80) == 100);
        REQUIRE(arena->Read<i32>(kSend + 0x80 + 240 * 4) == -200);
    }
    SECTION("limiter routes each processed channel to its own destination") {
        LimiterSpecific limit{};
        limit.inputs[1] = limit.outputs[0] = 1;
        limit.channel_count = limit.channel_count_max = 2;
        limit.sample_rate = 48000;
        limit.input_gain = limit.output_gain = limit.threshold = 1;
        in.effects[0].enabled = 1;
        std::memcpy(in.effects[0].specific, &limit, sizeof(limit));
        Start();
        mixer->Tick();
        REQUIRE(arena->Read<i32>(kSend + 0x80) == -200);
        REQUIRE(arena->Read<i32>(kSend + 0x80 + 240 * 4) == 100);
    }
}

TEST_CASE_METHOD(Fixture, "stereo circular sink wraps in channel blocks and matches interleaved output") {
    Start();
    in.sinks[2].in_use = 1;
    Tone(0, 0, 48000, 1000, 0.005, 1);
    Tone(1, 0, 48000, 1600, 0.005, 1);
    for (int i = 0; i < 100; ++i) {
        Advance();
    }
    REQUIRE(arena->Read<u32>(kStatus + 10 * 16 + 2 * 32) == 19 * 960);
    const auto left = Level<i16>(kCircular, 0, 1000);
    const auto right = Level<i16>(kCircular, 1, 1600);
    CAPTURE(left, right);
    REQUIRE(std::abs(left / 0.005 - 1) < 0.02);
    REQUIRE(std::abs(right / 0.005 - 1) < 0.02);
    REQUIRE(Level<i16>(kCircular, 0, 1600) < 0.00025);
    REQUIRE(Level<i16>(kCircular, 1, 1000) < 0.00025);
    const auto block = arena->Read<std::array<i16, 480>>(kCircular + 19 * 960).value();
    for (u32 n = 0; n < 240; ++n) {
        REQUIRE(pcm[2 * n] == block[n]);
        REQUIRE(pcm[2 * n + 1] == block[n + 240]);
    }
}

TEST_CASE_METHOD(Fixture, "malformed updates cannot replace the running graph or clear its event") {
    Tone(0, 0, 48000, 1000, 0.25, 1);
    Start();
    mixer->Tick();
    mixer->Tick();
    const auto original = pcm;
    REQUIRE(event->IsSignaled());
    in.header.voice_size = UINT32_MAX;
    Submit(errors::kInvalidUpdateInfo);
    in.header.voice_size = sizeof(in.voices);
    in.mixes[1].destination = 1;
    Submit(errors::kInvalidUpdateInfo);
    in.mixes[1].destination = 0;
    in.pools[0].state = 2;
    Submit(errors::kInvalidUpdateInfo);
    in.pools[0].state = 5;
    in.voices[0].wave_buffers[0].sent = 0;
    in.voices[0].wave_buffers[0].address = UINT64_MAX;
    Submit(errors::kInvalidUpdateInfo);
    REQUIRE(event->IsSignaled());
    mixer->Tick();
    REQUIRE(pcm == original);
}

TEST_CASE_METHOD(Fixture, "a failed pool detach keeps guest pages pinned until every source is removed") {
    Start();
    REQUIRE_FALSE(arena->Unmap(kPool, 0x100000).Ok());
    in.pools[0].state = 2;
    Submit(errors::kInvalidUpdateInfo);
    REQUIRE_FALSE(arena->Unmap(kPool, 0x100000).Ok());
    in.effects[1].enabled = 0;
    Submit();
    REQUIRE(in.pools[0].state == 3);
    REQUIRE(arena->Unmap(kPool, 0x100000).Ok());
    mixer->Tick();
    REQUIRE(event->IsSignaled());
}

TEST_CASE_METHOD(Fixture, "mono ADPCM prediction carries across queued waves and releases both slots") {
    Tone(0, 0, 48000, 1000, 0.25, 1);
    auto& voice = in.voices[0];
    voice.format = 6;
    voice.flags = 2;
    voice.data_address = kRight;
    voice.data_size = 32;
    REQUIRE(arena->Write(kRight, std::array<i16, 16>{2048, 0}));
    voice.wave_buffer_count = 2;
    for (u32 i = 0; i < 2; ++i) {
        auto& wave = voice.wave_buffers[i];
        wave = {};
        wave.address = kLeft + i * 8;
        wave.size = 8;
        wave.end = 14;
        REQUIRE(arena->Write(wave.address, std::array<u8, 8>{4, 0x12, 0xf8, 0x70, 0, 0, 0, 0}));
    }
    Start();
    mixer->Tick();
    constexpr std::array<i16, 6> expected{16, 48, 32, -96, 16, 16};
    for (u32 i = 0; i < expected.size(); ++i) {
        REQUIRE(pcm[2 * i] == expected[i]);
        REQUIRE(pcm[28 + 2 * i] == expected[i] + 16);
    }
    REQUIRE(pcm[56] == 0);
    Submit();
    REQUIRE(arena->Read<u64>(kStatus) == 28);
    REQUIRE(arena->Read<u32>(kStatus + 8) == 2);
    mixer->Tick();
    REQUIRE(std::ranges::all_of(pcm, [](i16 sample) { return !sample; }));
}

TEST_CASE_METHOD(Fixture, "finite impulse renders the complete FIR tail without counting padding") {
    u8 quality = 0;
    std::array<i16, 8> response{5, -69, -32639, 68};
    SECTION("default") {}
    SECTION("high") {
        quality = 1;
        response = {0, -2, 16, -81, -32767, 134, -47, 12};
    }
    Tone(0, 0, 48000, 1000, 0, quality);
    auto& wave = in.voices[0].wave_buffers[0];
    wave = {};
    wave.address = kLeft;
    wave.size = sizeof(i16);
    wave.end = 1;
    wave.ended = 1;
    REQUIRE(arena->Write(kLeft, i16{-32768}));
    Start();
    mixer->Tick();
    for (u32 i = 0; i < response.size(); ++i) {
        CAPTURE(i);
        REQUIRE(pcm[2 * i] == response[i]);
    }
    REQUIRE(std::ranges::all_of(std::span{pcm}.subspan(16), [](i16 sample) { return !sample; }));
    Advance();
    REQUIRE(arena->Read<u64>(kStatus) == 0);
    REQUIRE(arena->Read<u32>(kStatus + 8) == 1);
    REQUIRE(std::ranges::all_of(pcm, [](i16 sample) { return !sample; }));
}

TEST_CASE_METHOD(Fixture, "a wave arriving after a temporary gap resumes the same voice and counters") {
    Tone(0, 0, 48000, 1000, 0, 1);
    auto& v = in.voices[0];
    auto& first = v.wave_buffers[0];
    first = {};
    first.address = kLeft;
    first.size = 480;
    first.end = 240;
    REQUIRE(arena->Write(kLeft + 478, i16{-32768}));
    Start();
    mixer->Tick();
    v.wave_buffer_count = 0;
    Advance();
    REQUIRE(arena->Read<u64>(kStatus) == 240);
    REQUIRE(arena->Read<u32>(kStatus + 8) == 1);
    REQUIRE(pcm[6] == -32767);
    auto& second = v.wave_buffers[1];
    second = {};
    second.address = kRight;
    second.size = sizeof(i16);
    second.end = 1;
    v.wave_buffer_count = 1;
    v.wave_buffer_index = 1;
    REQUIRE(arena->Write(kRight, i16{16384}));
    Advance();
    REQUIRE(arena->Read<u64>(kStatus) == 240);
    REQUIRE(arena->Read<u32>(kStatus + 8) == 1);
    REQUIRE(pcm[8] == 16384);
    Advance();
    REQUIRE(arena->Read<u64>(kStatus) == 241);
    REQUIRE(arena->Read<u32>(kStatus + 8) == 2);
    REQUIRE(std::ranges::all_of(pcm, [](i16 sample) { return !sample; }));
}

TEST_CASE_METHOD(Fixture, "float PCM loops clip at the device boundary and reject a short wave") {
    Tone(0, 0, 48000, 1000, 0.25, 1);
    auto& voice = in.voices[0];
    voice.format = 5;
    voice.flags = 2;
    auto& wave = voice.wave_buffers[0];
    wave.end = 4;
    wave.size = 15;
    REQUIRE(arena->Write(kLeft, std::array<f32, 4>{-1, 0.5f, 2, -0.25f}));
    Submit(errors::kInvalidUpdateInfo);
    wave.size = 16;
    Start();
    mixer->Tick();
    REQUIRE(pcm[0] == -32768);
    REQUIRE(pcm[2] == 16384);
    REQUIRE(pcm[4] == 32767);
    REQUIRE(pcm[6] == -8192);
    REQUIRE(pcm[478] == -8192);
}

TEST_CASE("REV15 voice stride, dirty mixes, elapsed frame count and repeated IPC updates") {
    Fixture f(15);
    f.Tone(0, 1, 48000, 1000, 0.25, 1);
    f.in.mixes[1].volumes[0][0] = 0.5f;
    f.in.effects[1].enabled = 0;
    auto submit = [&](u32 dirty) {
        auto& h = f.in.header;
        h.voice_size = 8 * 0x188;
        h.mix_size = 0x20 + dirty * 0x930;
        h.total_size = sizeof(Update) + 8 * 24 + h.mix_size - sizeof(f.in.mixes);
        REQUIRE(f.arena->Write(kIn, f.in));
        u32 at = kIn + offsetof(Update, voices);
        for (auto& voice : f.in.voices) {
            const auto raw = std::bit_cast<std::array<u8, 0x170>>(voice);
            std::array<u8, 0x188> modern{};
            std::copy_n(raw.begin(), 0x24, modern.begin());
            std::copy(raw.begin() + 0x3c, raw.end(), modern.begin() + 0x54);
            REQUIRE(f.arena->Write(at, modern));
            at += sizeof(modern);
        }
        REQUIRE(f.arena->Write(at, f.in.effects));
        at += sizeof(f.in.effects);
        REQUIRE(f.arena->Write(at, std::array<u32, 8>{0, dirty}));
        at += 0x20;
        if (dirty) {
            REQUIRE(f.arena->Write(at, f.in.mixes));
            at += sizeof(f.in.mixes);
        }
        REQUIRE(f.arena->Write(at, f.in.sinks));
        REQUIRE(f.arena->Write(at + sizeof(f.in.sinks), f.in.performance));
        f.Call(f.renderer, {.command = 4, .send = {{kIn, h.total_size}}, .receive = {{kOut, 0x1000}, {}}});
    };
    submit(2);
    f.Call(f.renderer, {5});
    f.mixer->Tick();
    REQUIRE(f.event->IsSignaled());
    f.in.voices[0].is_new = 0;
    f.in.voices[0].wave_buffers[0].sent = 1;
    f.in.pools[0].state = 5;
    submit(0);
    REQUIRE_FALSE(f.event->IsSignaled());
    const auto reply = f.arena->Read<UpdateHeader>(kOut).value();
    REQUIRE(reply.render_info_size == 16);
    REQUIRE(reply.effect_size == 2 * 0x90);
    REQUIRE(f.arena->Read<u64>(kOut + reply.total_size - 16) == 1);
    REQUIRE(f.arena->Read<u64>(kStatus) == 240);
    f.mixer->Tick();
    REQUIRE(std::ranges::max(f.pcm) > 4000);
    REQUIRE(std::ranges::max(f.pcm) < 4200);
}

} // namespace
} // namespace lichii::os::service::audio::test
