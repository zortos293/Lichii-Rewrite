#pragma once

#include <memory>

#include "host/input/hub.hpp"

namespace lichii::input {

class Sdl {
public:
    explicit Sdl(Hub& hub);
    ~Sdl();
    bool Ready() const { return impl_ != nullptr; }
    void Pump();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace lichii::input
