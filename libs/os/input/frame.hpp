#pragma once

#include <array>
#include <functional>
#include <optional>

#include "base/types.hpp"

namespace lichii::os::input {

enum class Style : u32 { None = 0, FullKey = 1, Handheld = 2, JoyDual = 4, JoyLeft = 8, JoyRight = 16 };

struct Stick {
    i16 x{}, y{};
};

struct Pad {
    Style style{};
    u64 buttons{};
    Stick left{}, right{};
};

struct Touch {
    u32 x, y;
};

struct Frame {
    std::array<Pad, 8> players{};
    Pad handheld{};
    std::optional<Touch> touch;
};

using Feed = std::function<void(const Frame&)>;

} // namespace lichii::os::input
