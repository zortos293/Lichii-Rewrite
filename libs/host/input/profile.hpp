#pragma once

#include <bitset>
#include <expected>
#include <string>
#include <string_view>

#include "host/input/state.hpp"

namespace lichii::input {

struct Calibration {
    Stick center{};
    Stick negative{1, 1}, positive{1, 1};
    f32 dead_zone{0.12f};
    Stick Apply(Stick raw) const;
    bool operator==(const Calibration&) const = default;
};

struct DesktopState {
    std::bitset<256> keys;
    std::bitset<32> mouse;
    Stick movement;
    Time moved;
};

class Profile {
public:
    Profile();
    static std::expected<Profile, size_t> Parse(std::string_view text);
    std::string Serialize() const;
    bool operator==(const Profile&) const = default;
    void Apply(State& state, Kind source = Kind::Gamepad) const;
    void ApplyDesktop(State& state, const DesktopState& desktop, Time now) const;

private:
    static constexpr u8 kCount = std::to_underlying(Button::Count);
    std::array<Calibration, 2> sticks_;
    std::array<Button, kCount> buttons_;
    std::array<u8, 256> keys_;
    std::array<u8, 32> mouse_;
    f32 threshold_{0.5f};
    f32 sensitivity_{0.04f};
    bool swap_sticks_{};
};

} // namespace lichii::input
