#include "session/core/audio.hpp"

#include "base/log.hpp"
#include "os/service/audio/register.hpp"

namespace lichii::session {
namespace {

host::audio::Levels Levels(const settings::Audio& settings) {
    return {settings.muted ? 0 : settings.volume, settings.sound == settings::Sound::Mono};
}

} // namespace

void Audio::Set(const settings::Audio& settings) {
    settings_ = settings;
    if (output_) {
        output_->Input()->Set(Levels(settings_));
    }
}

bool Audio::Initialize() {
    switch (settings_.engine) {
    case settings::AudioEngine::Null:
        return false;
    case settings::AudioEngine::Cubeb:
        Log(LogLevel::Warning, "Audio", "Cubeb is unavailable; continuing silently");
        return false;
    case settings::AudioEngine::Auto:
    case settings::AudioEngine::Sdl3:
        return system_.Initialize();
    }
}

bool Audio::Start(os::service::ServiceRegistry& registry) {
    Stop();
    if (settings_.engine != settings::AudioEngine::Auto && settings_.engine != settings::AudioEngine::Sdl3) {
        return false;
    }
    auto output = system_.Open(settings_.output_device);
    if (!output) {
        return false;
    }
    auto queue = output->Input();
    queue->Set(Levels(settings_));
    static_assert(host::audio::kSamples == os::audio::kFrames * 2);
    auto mixer = std::make_shared<os::audio::Mixer>(
        [queue](std::span<const i16> samples) { queue->Push(samples.first<host::audio::kSamples>()); });
    os::service::audio::Register(registry, std::move(mixer));
    output_ = std::move(output);
    return true;
}

} // namespace lichii::session
