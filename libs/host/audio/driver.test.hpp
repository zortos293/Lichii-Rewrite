#pragma once

#include <SDL3/SDL.h>
#include <catch2/catch_test_macros.hpp>

namespace lichii::host::audio::test {

inline void Disk(const char* path) {
    REQUIRE(SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "disk", SDL_HINT_OVERRIDE));
    REQUIRE(SDL_SetHintWithPriority(SDL_HINT_AUDIO_DISK_OUTPUT_FILE, path, SDL_HINT_OVERRIDE));
    REQUIRE(SDL_SetHintWithPriority(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "512", SDL_HINT_OVERRIDE));
}

inline void Unavailable() {
    REQUIRE(SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "lichii-invalid-audio", SDL_HINT_OVERRIDE));
}

} // namespace lichii::host::audio::test
