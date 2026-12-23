#pragma once

#include "os/audio/mixer.hpp"
#include "os/service/family.hpp"

namespace lichii::os::service::audio {

void Register(ServiceRegistry& registry, std::shared_ptr<os::audio::Mixer> mixer = {});

} // namespace lichii::os::service::audio
