// SPDX-FileCopyrightText: Copyright 2025 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 Amberlith contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "os/audio/renderer.hpp"

#include <algorithm>
#include <cmath>

#include "os/service/audio/audio.results.hpp"

namespace lichii::os::audio {
namespace {

using namespace wire;
using result::audio::kInvalidUpdateInfo;

template <class T>
T Read(std::span<const u8>& input) {
    T value;
    std::memcpy(&value, input.data(), sizeof(T));
    input = input.subspan(sizeof(T));
    return value;
}

template <class T>
void Write(std::span<u8>& output, const T& value, u32 stride = sizeof(T)) {
    std::memcpy(output.data(), &value, sizeof(T));
    output = output.subspan(stride);
}

bool ValidChannels(const i8* indices, u32 count, u32 capacity, u32 buffers) {
    return count && count <= capacity && std::all_of(indices, indices + count, [buffers](i8 index) {
               return index >= 0 && static_cast<u32>(index) < buffers;
           });
}

} // namespace

u32 Config::OutputSize() const {
    return 0x40 + Pools() * 0x10 + voices * 0x10 + effects * EffectStatusSize() + sinks * 0x20 + 0x10 + 0xb0 +
           (Version() >= 5 ? 0x10u : 0u);
}

u64 Config::WorkSize() const {
    const u64 bytes = OutputSize() + Pools() * sizeof(PoolIn) + voices * (VoiceSize() + sizeof(ResourceIn)) +
                      effects * sizeof(EffectIn) + mixes * sizeof(MixIn) + sinks * sizeof(SinkIn) +
                      buffers * kFrames * sizeof(f32) + 0x80;
    return (bytes + 4095) & ~u64{4095};
}

Renderer::Renderer(Config config) : config_(config), channels_(config.buffers) {
    graph_.pools.resize(config.Pools());
    graph_.voices.resize(config.voices);
    graph_.resources.resize(config.voices);
    graph_.mixes.resize(config.mixes);
    graph_.offsets.resize(config.mixes);
    graph_.effects.resize(config.effects);
    graph_.sinks.resize(config.sinks);
}

Result Renderer::Update(AddressSpace& memory, std::span<const u8> input, std::span<u8> output) {
    const auto& c = config_;
    if (input.size() < sizeof(UpdateHeader) || output.size() < c.OutputSize()) {
        return result::audio::kInsufficientBuffer;
    }
    const auto h = Read<UpdateHeader>(input);
    const u32 dirty = c.Version() >= 7 ? 0x20 : 0;
    if (h.revision != c.revision || h.behaviour_size != sizeof(BehaviourIn) ||
        h.pool_size != c.Pools() * sizeof(PoolIn) || h.resource_size != c.voices * sizeof(ResourceIn) ||
        h.voice_size != c.voices * c.VoiceSize() || h.effect_size != c.effects * sizeof(EffectIn) ||
        h.mix_size < dirty || h.mix_size > dirty + c.mixes * sizeof(MixIn) ||
        (h.mix_size - dirty) % sizeof(MixIn) || (!dirty && h.mix_size != c.mixes * sizeof(MixIn)) ||
        h.sink_size != c.sinks * sizeof(SinkIn) || h.performance_size != sizeof(PerformanceIn) ||
        h.splitter_size || h.render_info_size) {
        return kInvalidUpdateInfo;
    }
    const u32 body = h.behaviour_size + h.pool_size + h.resource_size + h.voice_size + h.effect_size +
                     h.mix_size + h.sink_size + h.performance_size;
    if (input.size() < body || h.total_size != sizeof(UpdateHeader) + body ||
        Read<BehaviourIn>(input).revision != c.revision) {
        return kInvalidUpdateInfo;
    }

    Graph next = graph_;
    for (auto& pool : next.pools) {
        const auto p = Read<PoolIn>(input);
        pool.transition = 0;
        if (p.state == 4) {
            if (!p.address || !p.size || (p.size | p.address) % 4096) {
                return kInvalidUpdateInfo;
            }
            auto pins = std::make_shared<memory::Pins>(memory);
            auto* data = pins->Access(p.address, p.size, MemoryPermission::ReadWrite);
            if (!data) {
                return kInvalidUpdateInfo;
            }
            pool = {p.address, {data, p.size}, std::move(pins), 5};
        } else if (p.state == 2) {
            if (!pool.pins || p.address != pool.address || p.size != pool.bytes.size()) {
                return kInvalidUpdateInfo;
            }
            pool = {};
            pool.transition = 3;
        } else if (p.state == 5 && (!pool.pins || p.address != pool.address || p.size != pool.bytes.size())) {
            return kInvalidUpdateInfo;
        } else if (p.state > 6) {
            return kInvalidUpdateInfo;
        }
    }
    for (auto& r : next.resources) {
        r = Read<ResourceIn>(input);
    }
    for (auto& voice : next.voices) {
        VoiceIn v{};
        if (c.Version() < 15) {
            v = Read<VoiceIn>(input);
        } else {
            constexpr auto start = offsetof(VoiceIn, biquads);
            constexpr auto tail = offsetof(VoiceIn, wave_buffer_count);
            std::memcpy(&v, input.data(), start);
            v.biquads[0] = input[start];
            v.biquads[12] = input[start + 24];
            std::memcpy(reinterpret_cast<u8*>(&v) + tail, input.data() + tail + 24, sizeof(v) - tail);
            input = input.subspan(c.VoiceSize());
        }
        if (!v.in_use || v.is_new || !voice.info.in_use) {
            voice = {};
            voice.slot = v.wave_buffer_index;
        }
        voice.info = v;
    }
    for (auto& effect : next.effects) {
        effect.info = Read<EffectIn>(input);
    }
    if (dirty) {
        const auto header = Read<std::array<u32, 8>>(input);
        if (header[1] != (h.mix_size - dirty) / sizeof(MixIn)) {
            return kInvalidUpdateInfo;
        }
        for (u32 i = 0; i < header[1]; ++i) {
            const auto m = Read<MixIn>(input);
            if (static_cast<u32>(m.mix_id) >= c.mixes) {
                return kInvalidUpdateInfo;
            }
            next.mixes[static_cast<u32>(m.mix_id)] = m;
        }
    } else {
        for (auto& mix : next.mixes) {
            mix = Read<MixIn>(input);
        }
    }
    for (auto& sink : next.sinks) {
        const auto s = Read<SinkIn>(input);
        if (!s.in_use || !sink.info.in_use || sink.info.type != s.type) {
            sink = {};
        }
        sink.info = s;
    }
    if (!next.Prepare(c)) {
        return kInvalidUpdateInfo;
    }
    graph_ = std::move(next);
    Reply(output.first(c.OutputSize()));
    return kSuccess;
}

std::span<u8> Renderer::Graph::View(u64 address, u64 size) const {
    for (const auto& pool : pools) {
        const auto offset = address - pool.address;
        if (address >= pool.address && offset < pool.bytes.size() && size <= pool.bytes.size() - offset) {
            return pool.bytes.subspan(offset, size);
        }
    }
    return {};
}

bool Renderer::Graph::Prepare(const Config& config) {
    order.clear();
    std::vector<u32> incoming(mixes.size());
    u32 used = 0;
    for (u32 i = 0; i < mixes.size(); ++i) {
        const auto& m = mixes[i];
        if (!m.in_use) {
            continue;
        }
        if (m.mix_id != static_cast<i32>(i) || m.sample_rate != 48000 || !m.buffer_count ||
            m.buffer_count > 24 || m.buffer_count > config.buffers - used) {
            return false;
        }
        offsets[i] = used;
        used += m.buffer_count;
        if (i) {
            const auto dest = static_cast<u32>(m.destination);
            if (dest >= mixes.size() || !mixes[dest].in_use) {
                return false;
            }
            ++incoming[dest];
        }
    }
    for (u32 i = 0; i < mixes.size(); ++i) {
        if (mixes[i].in_use && !incoming[i]) {
            order.push_back(i);
        }
    }
    for (std::size_t i = 0; i < order.size(); ++i) {
        if (order[i]) {
            const auto dest = static_cast<u32>(mixes[order[i]].destination);
            if (!--incoming[dest]) {
                order.push_back(dest);
            }
        }
    }
    if (!mixes[0].in_use || std::ranges::any_of(incoming, [](u32 n) { return n != 0; })) {
        return false;
    }
    for (auto& voice : voices) {
        if (voice.info.in_use && !Bind(voice, config.Version())) {
            return false;
        }
    }
    effect_order.clear();
    for (u32 i = 0; i < effects.size(); ++i) {
        auto& effect = effects[i];
        if (effect.info.enabled) {
            if (!Bind(effect)) {
                return false;
            }
            effect_order.push_back(i);
        }
    }
    std::ranges::sort(effect_order, {}, [&](u32 i) { return effects[i].info.process_order; });
    for (auto& sink : sinks) {
        if (sink.info.in_use && !Bind(sink)) {
            return false;
        }
    }
    return true;
}

bool Renderer::Graph::Bind(Voice& voice, u32 version) {
    const auto& v = voice.info;
    if (v.play_state == 1 && !v.wave_buffer_count) {
        voice.waves = {};
        return true;
    }
    const f32 ratio = (v.flags & 2) ? 1.f : v.pitch * static_cast<f32>(v.sample_rate) / 48000;
    if (v.mix_id >= mixes.size() || !mixes[v.mix_id].in_use || v.play_state > 2 || !v.channel_count ||
        v.channel_count > 6 || v.quality > 2 || !(ratio >= 1.f / 32768 && ratio <= 16) ||
        v.wave_buffer_count > 4 || voice.slot >= 4 || v.flush_count || v.biquads[0] || v.biquads[12]) {
        return false;
    }
    if (v.format == 6) {
        const auto data = View(v.data_address, v.data_size);
        if (v.channel_count != 1 || data.size() < sizeof(voice.adpcm.coefficients)) {
            return false;
        }
        std::memcpy(voice.adpcm.coefficients.data(), data.data(), sizeof(voice.adpcm.coefficients));
    } else if (v.format != 2 && v.format != 5) {
        return false;
    }
    voice.step = static_cast<u32>(ratio * 32768);
    for (u32 i = 0; i < v.channel_count; ++i) {
        if (v.resources[i] >= resources.size()) {
            return false;
        }
    }
    for (u32 i = 0; i < 4; ++i) {
        auto& wave = voice.waves[i];
        if (!v.wave_buffers[i].sent && v.wave_buffers[i].size) {
            wave.info = v.wave_buffers[i];
        }
        auto& w = wave.info;
        if (!w.size) {
            continue;
        }
        if (w.start < 0 || w.end <= w.start) {
            return false;
        }
        const auto end = static_cast<u32>(w.end);
        if (version < 8) {
            w.loop_count = -1;
            w.loop_end = 0;
        }
        if (w.loop && w.loop_end && (w.loop_start >= w.loop_end || w.loop_end > end)) {
            return false;
        }
        wave.bytes = View(w.address, w.size);
        if (v.format == 6) {
            const u64 required = (end - 1) / 14 * 8 + 2 + (end - 1) % 14 / 2;
            wave.context = View(w.context, w.context_size);
            if (required > wave.bytes.size() || (w.context_size && wave.context.size() < 6)) {
                return false;
            }
        } else if (static_cast<u64>(end) * (v.format == 2 ? 2 : 4) * v.channel_count > wave.bytes.size()) {
            return false;
        }
        if (i == voice.slot &&
            voice.offset >=
                (voice.loops && w.loop_end ? w.loop_end - w.loop_start : end - static_cast<u32>(w.start))) {
            return false;
        }
    }
    return true;
}

bool Renderer::Graph::Bind(Effect& effect) {
    const auto& e = effect.info;
    if (e.mix_id >= mixes.size() || !mixes[e.mix_id].in_use) {
        return false;
    }
    const u32 buffers = mixes[e.mix_id].buffer_count;
    if (e.type == 7) {
        auto& l = effect.limiter;
        std::memcpy(&l, e.specific, sizeof(l));
        if (!ValidChannels(l.inputs, l.channel_count, 6, buffers) ||
            !ValidChannels(l.outputs, l.channel_count, 6, buffers) || l.mode > 1 || l.look_ahead_min < 0 ||
            l.look_ahead_min > 4800 || !(l.threshold > 0) ||
            !(l.attack >= 0 && l.attack <= 1 && l.release >= 0 && l.release <= 1)) {
            return false;
        }
        for (u32 i = 0; i < l.channel_count; ++i) {
            auto& channel = effect.channels[i];
            const auto length = static_cast<u32>(l.look_ahead_min);
            if (e.is_new || channel.delay.size() != length) {
                channel = {};
                channel.delay.resize(length);
            }
        }
        return true;
    }
    if (e.type == 2) {
        auto& a = effect.aux;
        std::memcpy(&a, e.specific, sizeof(a));
        if (!ValidChannels(a.inputs, a.count, 24, buffers) ||
            !ValidChannels(a.outputs, a.count, 24, buffers) || a.count_max < a.count * kFrames ||
            a.sample_size != sizeof(i32)) {
            return false;
        }
        effect.send = View(a.send, a.count_max * sizeof(i32));
        effect.receive = View(a.return_, a.count_max * sizeof(i32));
        effect.send_info = View(a.send_info, 0x80);
        effect.receive_info = View(a.return_info, 0x80);
        return !effect.send.empty() && !effect.receive.empty() && !effect.send_info.empty() &&
               !effect.receive_info.empty();
    }
    return false;
}

bool Renderer::Graph::Bind(Sink& sink) {
    if (sink.info.type == 1) {
        auto& d = sink.device;
        std::memcpy(&d, sink.info.specific, sizeof(d));
        return ValidChannels(d.inputs, d.input_count, 2, mixes[0].buffer_count);
    }
    if (sink.info.type == 2) {
        auto& s = sink.circular;
        std::memcpy(&s, sink.info.specific, sizeof(s));
        sink.ring = View(s.address, s.size);
        return ValidChannels(s.inputs, s.input_count, 6, mixes[0].buffer_count) && s.format == 2 && s.size &&
               s.size % (kFrames * s.input_count * 2) == 0 && sink.offset < s.size && !sink.ring.empty();
    }
    return false;
}

void Renderer::Reply(std::span<u8> output) const {
    std::ranges::fill(output, 0);
    const auto& c = config_;
    UpdateHeader h{};
    h.revision = c.revision;
    h.pool_size = c.Pools() * 0x10;
    h.voice_size = c.voices * 0x10;
    h.effect_size = c.effects * c.EffectStatusSize();
    h.sink_size = c.sinks * 0x20;
    h.performance_size = 0x10;
    h.behaviour_size = 0xb0;
    h.render_info_size = c.Version() >= 5 ? 0x10 : 0;
    h.total_size = c.OutputSize();
    Write(output, h);
    for (const auto& pool : graph_.pools) {
        Write(output, PoolOut{pool.transition, {}});
    }
    for (const auto& voice : graph_.voices) {
        Write(output, voice.status);
    }
    for (const auto& effect : graph_.effects) {
        Write(output, EffectOut{static_cast<u8>(effect.info.enabled ? 3 : 4), {}}, c.EffectStatusSize());
    }
    for (const auto& sink : graph_.sinks) {
        Write(output, SinkOut{sink.offset, {}});
    }
    Write(output, PerformanceOut{});
    Write(output, BehaviourOut{});
    if (h.render_info_size) {
        Write(output, frames_);
    }
}

} // namespace lichii::os::audio
