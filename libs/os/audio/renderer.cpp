// SPDX-FileCopyrightText: Copyright 2026 Amberlith contributors
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "os/audio/renderer.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace lichii::os::audio {
namespace {

using Filter = std::array<f32, 8>;
using Table = std::array<Filter, 128>;

double Bessel(double x) {
    double sum = 1, term = 1;
    for (int k = 1; k < 64 && term > sum * 1e-17; ++k) {
        term *= x * x / (4 * k * k);
        sum += term;
    }
    return sum;
}

Table Coefficients(u32 taps, double cutoff, double gain, double beta) {
    using std::numbers::pi;
    Table table{};
    const double last = 128 * taps - 1;
    const auto norm = Bessel(beta);
    for (u32 phase = 0; phase < 128; ++phase) {
        for (u32 k = 0; k < taps; ++k) {
            const double n = 128 * k + 127 - phase;
            const double x = pi * cutoff * (n - last / 2) / 128;
            const double u = 2 * n / last - 1;
            const double window = beta != 0 ? Bessel(beta * std::sqrt(1 - u * u)) / norm
                                            : 0.54 - 0.46 * std::cos(2 * pi * n / last);
            table[phase][k] = static_cast<f32>(std::round(gain * cutoff * std::sin(x) / x * window) / 32768);
        }
    }
    return table;
}

const Table& Resampler(u8 quality, u32 step) {
    static const std::array tables{
        Coefficients(4, 0.999998, 32640.38, 0),       Coefficients(4, 0.752909, 34914.86, 7.02743),
        Coefficients(4, 0.499991, 38852.97, 0),       Coefficients(8, 1024.0 / 1023, 32735.86, 5.9),
        Coefficients(8, 768.0 / 1023, 32787.99, 5.9), Coefficients(8, 512.0 / 1023, 32740.59, 5.9)};
    const u32 band = step <= 32768 ? 0 : step * 10 < 13 * 32768 ? 1 : 2;
    return tables[(quality == 1 ? 3 : 0) + band];
}

template <class T>
T Load(std::span<const u8> bytes, std::size_t offset) {
    T value;
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
}

template <class T>
void Store(std::span<u8> bytes, std::size_t offset, T value) {
    std::memcpy(bytes.data() + offset, &value, sizeof(value));
}

} // namespace

std::span<Renderer::Channel> Renderer::Mix(u32 id) {
    return std::span{channels_}.subspan(graph_.offsets[id], graph_.mixes[id].buffer_count);
}

f32 Renderer::Adpcm::Decode(const Wave& wave, u32 index, bool first) {
    const auto base = index / 14 * 8;
    if (first && !wave.context.empty()) {
        header = Load<u16>(wave.context, 0);
        recent = Load<i16>(wave.context, 2);
        older = Load<i16>(wave.context, 4);
    }
    if (index % 14 == 0 || (first && wave.context.empty())) {
        header = wave.bytes[base];
    }
    const auto packed = wave.bytes[base + 1 + index % 14 / 2];
    const int nibble = index & 1 ? packed & 15 : packed >> 4;
    const int delta = (nibble < 8 ? nibble : nibble - 16) * (1 << (header & 15));
    const auto pair = (header >> 4 & 7u) * 2;
    const i64 prediction = i64{coefficients[pair]} * recent + i64{coefficients[pair + 1]} * older;
    older = recent;
    recent = static_cast<i16>(std::clamp<i64>(delta + ((prediction + 1024) >> 11), -32768, 32767));
    return recent;
}

bool Renderer::Voice::Decode() {
    auto& wave = waves[slot];
    if (wave.bytes.empty()) {
        bool pending = false;
        for (u32 ch = 0; ch < info.channel_count; ++ch) {
            auto& samples = history[ch];
            std::shift_left(samples.begin(), samples.end(), 1);
            samples.back() = 0;
            pending |= std::ranges::any_of(samples, [](f32 value) { return value != 0; });
        }
        return pending;
    }
    auto& w = wave.info;
    const bool region = loops && w.loop_end;
    const auto index = (region ? w.loop_start : static_cast<u32>(w.start)) + offset;
    const auto end = region ? w.loop_end : static_cast<u32>(w.end);
    for (u32 ch = 0; ch < info.channel_count; ++ch) {
        const auto pos = static_cast<std::size_t>(index) * info.channel_count + ch;
        auto& samples = history[ch];
        std::shift_left(samples.begin(), samples.end(), 1);
        if (info.format == 6) {
            samples.back() = adpcm.Decode(wave, index, !offset);
        } else if (info.format == 5) {
            samples.back() = Pcm(Load<f32>(wave.bytes, pos * sizeof(f32)) * 32768);
        } else {
            samples.back() = Load<i16>(wave.bytes, pos * sizeof(i16));
        }
    }
    ++offset;
    ++status.played;
    if (index + 1 == end) {
        offset = 0;
        if (w.loop && (w.loop_count < 0 || loops < static_cast<u32>(w.loop_count))) {
            ++loops;
            if (info.flags & 1) {
                status.played = 0;
            }
        } else {
            if (w.ended) {
                status.played = 0;
            }
            loops = 0;
            wave = {};
            slot = (slot + 1) % 4;
            ++status.consumed;
        }
    }
    return true;
}

void Renderer::Play(Voice& voice) {
    const auto& v = voice.info;
    auto mix = Mix(v.mix_id);
    const auto& table = Resampler(v.quality, voice.step);
    const u32 taps = (v.flags & 2) || v.quality == 2 ? 1 : v.quality == 1 ? 8 : 4;
    for (u32 frame = 0; frame < kFrames; ++frame) {
        voice.fraction += voice.step;
        const u32 advance = voice.fraction >> 15;
        voice.fraction &= 32767;
        for (u32 i = 0; i < advance; ++i) {
            if (!voice.Decode()) {
                return;
            }
        }
        const auto& filter = table[voice.fraction >> 8];
        for (u32 ch = 0; ch < v.channel_count; ++ch) {
            f32 sample = 0;
            for (u32 k = 0; k < taps; ++k) {
                sample += voice.history[ch][8 - taps + k] * (taps == 1 ? 1.f : filter[k]);
            }
            const auto& resource = graph_.resources[v.resources[ch]];
            for (u32 dest = 0; dest < mix.size(); ++dest) {
                mix[dest][frame] += sample * v.volume * resource.volumes[dest];
            }
        }
    }
}

f32 Renderer::Limiter::Apply(f32 input, const wire::LimiterSpecific& p) {
    const f32 sample = input * p.input_gain;
    const f32 level = std::abs(sample) / 32768;
    detector += (level - detector) * (level > detector ? p.attack : p.release);
    const f32 target = detector > p.threshold ? p.threshold / detector : 1;
    gain += (target - gain) * (target < gain ? p.attack : p.release);
    f32 delayed = sample;
    if (!delay.empty()) {
        delayed = std::exchange(delay[index], sample);
        index = index + 1 == delay.size() ? 0 : index + 1;
    }
    return delayed * gain * p.output_gain;
}

void Renderer::Effect::Apply(std::span<Channel> mix) {
    if (info.type == 7) {
        for (u32 frame = 0; frame < kFrames; ++frame) {
            std::array<f32, 6> limited;
            for (u32 i = 0; i < limiter.channel_count; ++i) {
                const auto& source = mix[static_cast<u32>(limiter.inputs[i])];
                limited[i] = channels[i].Apply(source[frame], limiter);
            }
            for (u32 i = 0; i < limiter.channel_count; ++i) {
                mix[static_cast<u32>(limiter.outputs[i])][frame] = limited[i];
            }
        }
        return;
    }
    u32 write = Load<u32>(send_info, 0x44) % aux.count_max;
    u32 read = Load<u32>(receive_info, 0x40) % aux.count_max;
    for (u32 i = 0; i < aux.count; ++i) {
        for (const auto value : mix[static_cast<u32>(aux.inputs[i])]) {
            const double sample = std::isfinite(value) ? std::round(value) : 0;
            Store(send, write * sizeof(i32), static_cast<i32>(std::clamp(sample, -2147483648., 2147483647.)));
            write = (write + 1) % aux.count_max;
        }
    }
    for (u32 i = 0; i < aux.count; ++i) {
        for (auto& dest : mix[static_cast<u32>(aux.outputs[i])]) {
            dest = static_cast<f32>(Load<i32>(receive, read * sizeof(i32)));
            read = (read + 1) % aux.count_max;
        }
    }
    Store(send_info, 0x44, write);
    Store(receive_info, 0x40, read);
}

void Renderer::Sink::Write(std::span<Channel> mix, Block& device_output) {
    if (info.type == 1) {
        for (u32 i = 0; i < 2; ++i) {
            const auto& source = mix[static_cast<u32>(device.inputs[i % device.input_count])];
            for (u32 j = 0; j < kFrames; ++j) {
                device_output[2 * j + i] += source[j];
            }
        }
    } else {
        for (u32 i = 0; i < circular.input_count; ++i) {
            for (f32 sample : mix[static_cast<u32>(circular.inputs[i])]) {
                Store(ring, offset, Pcm(sample));
                offset = (offset + 2) % circular.size;
            }
        }
    }
}

void Renderer::Render(Block& output) {
    if (graph_.order.empty()) {
        return;
    }
    std::ranges::fill(channels_, Channel{});
    for (auto& voice : graph_.voices) {
        if (voice.info.in_use && !voice.info.play_state) {
            Play(voice);
        }
    }
    for (const u32 id : graph_.order) {
        auto mix = Mix(id);
        const auto& params = graph_.mixes[id];
        for (const u32 index : graph_.effect_order) {
            auto& effect = graph_.effects[index];
            if (effect.info.mix_id == id) {
                effect.Apply(mix);
            }
        }
        for (auto& channel : mix) {
            for (auto& sample : channel) {
                sample *= params.volume;
            }
        }
        if (id) {
            auto dest = Mix(static_cast<u32>(params.destination));
            for (u32 i = 0; i < mix.size(); ++i) {
                for (u32 j = 0; j < dest.size(); ++j) {
                    if (const f32 gain = params.volumes[i][j]; gain != 0) {
                        for (u32 frame = 0; frame < kFrames; ++frame) {
                            dest[j][frame] += mix[i][frame] * gain;
                        }
                    }
                }
            }
        }
    }
    for (auto& sink : graph_.sinks) {
        if (sink.info.in_use) {
            sink.Write(Mix(0), output);
        }
    }
    ++frames_;
}

} // namespace lichii::os::audio
