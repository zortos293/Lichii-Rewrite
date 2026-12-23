#pragma once

#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <thread>
#include <vector>

#include "base/types.hpp"

namespace lichii::os::audio {

inline constexpr u32 kFrames = 240;
using Block = std::array<f32, kFrames * 2>;
using Output = std::function<void(std::span<const i16>)>;

struct Source {
    virtual ~Source() = default;
    virtual bool Render(Block& mix) = 0;
};

enum class Clock { Realtime, Manual };

class Mixer {
public:
    explicit Mixer(Output output = {}, Clock clock = Clock::Realtime)
        : output_(std::move(output)), clock_(clock) {}
    bool Add(const std::shared_ptr<Source>& source);
    void Tick();

    std::atomic<f32> volume{1};

private:
    Output output_;
    Clock clock_;
    std::mutex mutex_;
    std::vector<std::weak_ptr<Source>> sources_;
    std::jthread worker_;
};

i16 Pcm(f32 sample);

} // namespace lichii::os::audio
