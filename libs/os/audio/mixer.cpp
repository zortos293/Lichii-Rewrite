#include "os/audio/mixer.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace lichii::os::audio {

i16 Pcm(f32 sample) {
    return std::isfinite(sample) ? static_cast<i16>(std::round(std::clamp(sample, -32768.f, 32767.f))) : 0;
}

bool Mixer::Add(const std::shared_ptr<Source>& source) {
    std::lock_guard lock(mutex_);
    std::erase_if(sources_, [](const auto& weak) { return weak.expired(); });
    if (sources_.size() >= 32) {
        return false;
    }
    sources_.push_back(source);
    if (clock_ == Clock::Realtime && !worker_.joinable()) {
        worker_ = std::jthread([this](std::stop_token stop) {
            using namespace std::chrono;
            auto next = steady_clock::now();
            while (!stop.stop_requested()) {
                next += milliseconds(5);
                std::this_thread::sleep_until(next);
                Tick();
                if (steady_clock::now() > next + milliseconds(5)) {
                    next = steady_clock::now();
                }
            }
        });
    }
    return true;
}

void Mixer::Tick() {
    Block mix{};
    bool playing = false;
    {
        std::lock_guard lock(mutex_);
        for (auto& weak : sources_) {
            if (auto source = weak.lock()) {
                playing |= source->Render(mix);
            }
        }
    }
    if (playing && output_) {
        std::array<i16, kFrames * 2> samples;
        std::ranges::transform(mix, samples.begin(), [gain = volume.load()](f32 s) { return Pcm(s * gain); });
        output_(samples);
    }
}

} // namespace lichii::os::audio
