#pragma once

#include "host/audio/output.hpp"
#include "settings/catalog.hpp"

namespace lichii::os::service {
class ServiceRegistry;
}

namespace lichii::session {

class Audio {
public:
    void Set(const settings::Audio& settings);
    bool Initialize();
    bool Start(os::service::ServiceRegistry& registry);
    void Stop() { output_.reset(); }
    host::audio::Stats Statistics() const { return output_ ? output_->Statistics() : host::audio::Stats{}; }

private:
    settings::Audio settings_ = settings::SettingValues<settings::Audio>{}.Get<settings::Audio>();
    host::audio::System system_;
    std::unique_ptr<host::audio::Output> output_;
};

} // namespace lichii::session
