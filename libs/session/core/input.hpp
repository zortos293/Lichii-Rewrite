#pragma once

#include "host/input/sdl.hpp"
#include "os/input/frame.hpp"
#include "os/service/family.hpp"

namespace lichii::session {

class Players {
public:
    os::input::Frame Sample(const input::Hub& hub);

private:
    std::array<std::optional<input::Id>, 8> slots_{};
};

class Controllers {
public:
    explicit Controllers(os::service::ServiceRegistry& services);
    void Tick();

private:
    input::Hub hub_;
    input::Sdl driver_{hub_};
    Players players_;
    os::input::Feed publish_;
};

} // namespace lichii::session
