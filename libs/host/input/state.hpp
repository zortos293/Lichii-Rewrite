#pragma once

#include <array>
#include <chrono>
#include <optional>
#include <utility>

#include "base/types.hpp"

namespace lichii::input {

using Clock = std::chrono::steady_clock;
using Time = Clock::time_point;
enum class Kind { Gamepad, Left, Right, Pair, Desktop };
enum class Button : u8 {
    Y,
    X,
    B,
    A,
    RightSR,
    RightSL,
    R,
    ZR,
    Minus,
    Plus,
    RightStick,
    LeftStick,
    Home,
    Capture,
    C,
    Down,
    Up,
    Right,
    Left,
    LeftSR,
    LeftSL,
    L,
    ZL,
    GR,
    GL,
    Touchpad,
    Count
};

constexpr u32 Mask(Button button) {
    return 1u << std::to_underlying(button);
}

struct Stick {
    f32 x{}, y{}; // Right and up positive.
    bool operator==(const Stick&) const = default;
};

using Vector = std::array<f32, 3>;
struct Motion {
    Time at;
    Vector acceleration{}; // SDL axes, m/s²
    Vector gyro{};         // rad/s
};

struct Battery {
    enum class Power { Unknown, Wired, Discharging, Charging, Charged };
    Power power{};
    std::optional<u8> percent;
    std::optional<u16> millivolts;
};

struct Contact {
    u64 finger;
    f32 x, y, pressure;
};

struct Optical {
    u16 x, y;
    bool on_surface;
};

struct Hand {
    Stick stick;
    f32 trigger{};
    std::optional<Motion> motion;
    Battery battery;
    std::optional<Optical> mouse;
};

struct Band {
    f32 amplitude{};
    f32 hz{};
    bool operator==(const Band&) const = default;
};

struct Rumble {
    Band low{0, 80}, high{0, 160};
    bool operator==(const Rumble&) const = default;
    bool Silent() const { return low.amplitude == 0 && high.amplitude == 0; }
};

struct Output {
    std::array<Rumble, 2> rumble{};
    std::optional<u8> player; // Zero based.
    std::optional<std::array<u8, 3>> rgb;
    bool operator==(const Output&) const = default;
};

struct State {
    Time at;
    u32 buttons{};
    std::array<Hand, 2> hands{};
    std::array<std::optional<Contact>, 16> touches{};
    Output output{};

    bool Pressed(Button button) const { return (buttons & Mask(button)) != 0; }
    void Touch(Contact contact, bool down);
};

} // namespace lichii::input
