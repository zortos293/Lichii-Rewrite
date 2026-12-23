#pragma once

#include <array>
#include <atomic>
#include <memory>
#include <span>
#include <string_view>

#include "base/types.hpp"

struct SDL_AudioStream;

namespace lichii::host::audio {

inline constexpr size_t kSamples = 240 * 2;
using Block = std::array<i16, kSamples>;

struct Levels {
    i32 volume;
    bool mono;
};

class Queue {
public:
    static constexpr u32 kCapacity = 8;

    bool Push(std::span<const i16, kSamples> samples);
    bool Pop(Block& samples);
    void Set(Levels levels) { levels_.store(levels, std::memory_order_relaxed); }
    u32 Dropped() const { return dropped_.load(std::memory_order_relaxed); }

private:
    std::array<Block, kCapacity> blocks_;
    std::atomic<u32> write_{};
    std::atomic<u32> read_{};
    std::atomic<u32> dropped_{};
    std::atomic<Levels> levels_{Levels{100, false}};
};

struct Stats {
    u64 submitted;
    u32 dropped;
    u64 underruns;
    u64 errors;
};

class Output;

class System {
public:
    System() = default;
    ~System();
    System(const System&) = delete;
    System& operator=(const System&) = delete;

    bool Initialize();
    std::unique_ptr<Output> Open(std::string_view device) const;

private:
    bool initialized_ = false;
};

class Output {
public:
    ~Output();
    Output(const Output&) = delete;
    Output& operator=(const Output&) = delete;

    std::shared_ptr<Queue> Input() const { return queue_; }
    Stats Statistics() const;

private:
    friend class System;
    Output() = default;
    static void Feed(void* user, SDL_AudioStream* stream, int needed, int total);

    std::shared_ptr<Queue> queue_ = std::make_shared<Queue>();
    SDL_AudioStream* stream_ = nullptr;
    std::atomic<u64> submitted_{};
    std::atomic<u64> underruns_{};
    std::atomic<u64> errors_{};
};

} // namespace lichii::host::audio
