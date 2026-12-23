#pragma once

#include "os/audio/mixer.hpp"
#include "os/audio/wire.hpp"
#include "os/kernel/memory/memory.hpp"

namespace lichii::os::audio {

struct Config {
    u32 revision;
    u32 voices;
    u32 effects;
    u32 mixes;
    u32 buffers;
    u32 sinks;

    u32 Version() const { return (revision >> 24) - '0'; }
    u32 Pools() const { return 4 * voices + effects; }
    u32 VoiceSize() const { return Version() >= 15 ? 0x188 : 0x170; }
    u32 EffectStatusSize() const { return Version() >= 9 ? 0x90 : 0x10; }
    u32 OutputSize() const;
    u64 WorkSize() const;
};

class Renderer {
public:
    explicit Renderer(Config config);
    Result Update(AddressSpace& memory, std::span<const u8> input, std::span<u8> output);
    void Render(Block& mix);

private:
    using Channel = std::array<f32, kFrames>;
    struct Pool {
        u64 address;
        std::span<u8> bytes;
        std::shared_ptr<memory::Pins> pins;
        u32 transition;
    };
    struct Wave {
        wire::WaveBufferIn info;
        std::span<const u8> bytes;
        std::span<const u8> context;
    };
    struct Adpcm {
        std::array<i16, 16> coefficients{};
        i16 recent = 0;
        i16 older = 0;
        u16 header = 0;
        f32 Decode(const Wave& wave, u32 index, bool first);
    };
    struct Voice {
        wire::VoiceIn info{};
        std::array<Wave, 4> waves{};
        u32 slot = 0;
        u32 offset = 0;
        u32 fraction = 0;
        u32 step = 0;
        u32 loops = 0;
        Adpcm adpcm;
        std::array<std::array<f32, 8>, 6> history{};
        wire::VoiceOut status{};
        bool Decode();
    };
    struct Limiter {
        f32 detector = 0;
        f32 gain = 1;
        std::vector<f32> delay;
        u32 index = 0;
        f32 Apply(f32 input, const wire::LimiterSpecific& params);
    };
    struct Effect {
        wire::EffectIn info{};
        wire::LimiterSpecific limiter{};
        std::array<Limiter, 6> channels;
        wire::AuxSpecific aux{};
        std::span<u8> send, receive, send_info, receive_info;
        void Apply(std::span<Channel> mix);
    };
    struct Sink {
        wire::SinkIn info{};
        wire::DeviceSpecific device{};
        wire::CircularSpecific circular{};
        std::span<u8> ring;
        u32 offset = 0;
        void Write(std::span<Channel> mix, Block& device_output);
    };
    struct Graph {
        std::vector<Pool> pools;
        std::vector<wire::ResourceIn> resources;
        std::vector<Voice> voices;
        std::vector<wire::MixIn> mixes;
        std::vector<Effect> effects;
        std::vector<Sink> sinks;
        std::vector<u32> offsets, order, effect_order;

        std::span<u8> View(u64 address, u64 size) const;
        bool Prepare(const Config& config);
        bool Bind(Voice& voice, u32 version);
        bool Bind(Effect& effect);
        bool Bind(Sink& sink);
    };

    void Play(Voice& voice);
    std::span<Channel> Mix(u32 id);
    void Reply(std::span<u8> output) const;

    Config config_;
    Graph graph_;
    std::vector<Channel> channels_;
    u64 frames_ = 0;
};

} // namespace lichii::os::audio
