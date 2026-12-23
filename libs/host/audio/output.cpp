#include "host/audio/output.hpp"

#include <algorithm>

#include <SDL3/SDL.h>

#include "base/log.hpp"

namespace lichii::host::audio {
namespace {

void RegisterWorkerCleanup() {
    struct Cleanup {
        ~Cleanup() { SDL_CleanupTLS(); }
    };
    if (!SDL_IsMainThread()) {
        thread_local Cleanup cleanup;
    }
}

SDL_AudioDeviceID FindDevice(std::string_view name) {
    if (name == "auto") {
        return SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    }
    int count = 0;
    std::unique_ptr<SDL_AudioDeviceID[], decltype(&SDL_free)> devices{SDL_GetAudioPlaybackDevices(&count),
                                                                      SDL_free};
    for (int i = 0; i < count; ++i) {
        const auto id = devices[static_cast<size_t>(i)];
        if (const char* label = SDL_GetAudioDeviceName(id); label && name == label) {
            return id;
        }
    }
    return 0;
}

void Adjust(Block& block, Levels levels) {
    if (!levels.mono && levels.volume == 100) {
        return;
    }
    const auto scale = [levels](i32 sample) {
        return static_cast<i16>(std::clamp(sample * levels.volume / 100, -32768, 32767));
    };
    for (size_t i = 0; i < block.size(); i += 2) {
        if (levels.mono) {
            block[i] = block[i + 1] = scale((block[i] + block[i + 1]) / 2);
        } else {
            block[i] = scale(block[i]);
            block[i + 1] = scale(block[i + 1]);
        }
    }
}

} // namespace

bool Queue::Push(std::span<const i16, kSamples> samples) {
    static_assert(std::atomic<u32>::is_always_lock_free);
    const auto write = write_.load(std::memory_order_relaxed);
    if (write - read_.load(std::memory_order_acquire) == kCapacity) {
        dropped_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    std::ranges::copy(samples, blocks_[write % kCapacity].begin());
    write_.store(write + 1, std::memory_order_release);
    return true;
}

bool Queue::Pop(Block& samples) {
    const auto read = read_.load(std::memory_order_relaxed);
    if (read == write_.load(std::memory_order_acquire)) {
        return false;
    }
    samples = blocks_[read % kCapacity];
    read_.store(read + 1, std::memory_order_release);
    Adjust(samples, levels_.load(std::memory_order_relaxed));
    return true;
}

bool System::Initialize() {
    if (!initialized_ && !SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        Log(LogLevel::Warning, "Audio", "Cannot initialize SDL audio: {}", SDL_GetError());
        return false;
    }
    initialized_ = true;
    return true;
}

System::~System() {
    if (initialized_) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
    }
}

std::unique_ptr<Output> System::Open(std::string_view device) const {
    if (!initialized_) {
        return {};
    }
    RegisterWorkerCleanup();
    const auto id = FindDevice(device);
    if (!id) {
        Log(LogLevel::Warning, "Audio", "No matching playback device");
        return {};
    }
    constexpr SDL_AudioSpec spec{SDL_AUDIO_S16, 2, 48000};
    auto output = std::unique_ptr<Output>{new Output};
    output->stream_ = SDL_OpenAudioDeviceStream(id, &spec, Output::Feed, output.get());
    if (!output->stream_ || !SDL_ResumeAudioStreamDevice(output->stream_)) {
        Log(LogLevel::Warning, "Audio", "Cannot start playback: {}", SDL_GetError());
        return {};
    }
    return output;
}

Output::~Output() {
    if (stream_) {
        RegisterWorkerCleanup();
        SDL_DestroyAudioStream(stream_);
    }
}

void Output::Feed(void* user, SDL_AudioStream* stream, int needed, int) {
    auto& output = *static_cast<Output*>(user);
    constexpr int kBytes = sizeof(Block);
    Block block;
    for (; needed > 0; needed -= kBytes) {
        if (!output.queue_->Pop(block)) {
            if (output.submitted_.load(std::memory_order_relaxed)) {
                ++output.underruns_;
            }
            return;
        }
        if (!SDL_PutAudioStreamData(stream, block.data(), kBytes)) {
            ++output.errors_;
            return;
        }
        ++output.submitted_;
    }
}

Stats Output::Statistics() const {
    return {submitted_.load(), queue_->Dropped(), underruns_.load(), errors_.load()};
}

} // namespace lichii::host::audio
