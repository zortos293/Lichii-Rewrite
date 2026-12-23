#pragma once

#include "base/unimplemented.hpp"
#include "os/service/audio/audio.results.hpp"
#include "os/service/audio/audio.swipc.hpp"
#include "os/service/audio/register.hpp"

namespace lichii::os::service::audio {

namespace api = nn::audio::detail;
namespace dsp = os::audio;
namespace errors = result::audio;
using ipc::AppletResourceUserId;
using ipc::InBuffer;
using ipc::OutBuffer;
using Name = nn::audio::AudioDeviceName;

inline Result Unsupported(std::string_view name) {
    Unimplemented(name);
    return errors::kNotSupported;
}

std::shared_ptr<api::IAudioRendererManager> RendererManager(Process& client,
                                                            std::shared_ptr<dsp::Mixer> mixer);
std::shared_ptr<api::IAudioDevice> Device(std::shared_ptr<dsp::Mixer> mixer);
void RegisterOpus(ServiceRegistry& registry);

} // namespace lichii::os::service::audio
