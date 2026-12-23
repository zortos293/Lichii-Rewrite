#include "host/input/profile.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <span>
#include <sstream>

namespace lichii::input {
namespace {

using namespace std::literals;
constexpr auto kNames = std::to_array<std::string_view>(
    {"y",     "x",        "b",           "a",          "right_sr", "right_sl", "r",    "zr",
     "minus", "plus",     "right_stick", "left_stick", "home",     "capture",  "c",    "down",
     "up",    "right",    "left",        "left_sr",    "left_sl",  "l",        "zl",   "gr",
     "gl",    "touchpad", "none",        "west",       "east",     "south",    "north"});
constexpr auto kNone = std::to_underlying(Button::Count);
static_assert(kNames[kNone] == "none");

bool ValidAxis(f32 center, f32 negative, f32 positive) {
    return std::abs(center) < 1 && negative >= 0.01f && negative <= 2 && positive >= 0.01f && positive <= 2;
}

} // namespace

Stick Calibration::Apply(Stick raw) const {
    const auto axis = [](f32 x, f32 center, f32 negative, f32 positive) {
        return (x - center) / (x < center ? negative : positive);
    };
    const f32 x = axis(raw.x, center.x, negative.x, positive.x);
    const f32 y = axis(raw.y, center.y, negative.y, positive.y);
    const f32 distance = std::hypot(x, y);
    if (distance <= dead_zone) {
        return {};
    }
    const f32 scale = (std::min(distance, 1.f) - dead_zone) / ((1 - dead_zone) * distance);
    return {x * scale, y * scale};
}

Profile::Profile() {
    for (u8 i = 0; i < kCount; ++i) {
        buttons_[i] = static_cast<Button>(i);
    }
    keys_.fill(kNone);
    mouse_.fill(kNone);
    // USB HID keyboard usages: A/D/S/W, J/K/I/U, Q/E, Enter/Backspace and arrows.
    keys_[4] = kNone + 1;
    keys_[7] = kNone + 2;
    keys_[22] = kNone + 3;
    keys_[26] = kNone + 4;
    keys_[13] = std::to_underlying(Button::B);
    keys_[14] = std::to_underlying(Button::A);
    keys_[12] = std::to_underlying(Button::X);
    keys_[24] = std::to_underlying(Button::Y);
    keys_[20] = std::to_underlying(Button::L);
    keys_[8] = std::to_underlying(Button::R);
    keys_[40] = std::to_underlying(Button::Plus);
    keys_[42] = std::to_underlying(Button::Minus);
    keys_[79] = std::to_underlying(Button::Right);
    keys_[80] = std::to_underlying(Button::Left);
    keys_[81] = std::to_underlying(Button::Down);
    keys_[82] = std::to_underlying(Button::Up);
    mouse_[1] = std::to_underlying(Button::ZR);
    mouse_[3] = std::to_underlying(Button::ZL);
}

std::expected<Profile, size_t> Profile::Parse(std::string_view text) {
    Profile profile;
    std::istringstream lines{std::string{text}};
    lines.imbue(std::locale::classic());
    size_t number{};
    for (std::string line; std::getline(lines, line);) {
        ++number;
        std::istringstream row{line};
        row.imbue(std::locale::classic());
        std::string field;
        if (!(row >> field) || field.starts_with('#')) {
            continue;
        }
        const auto binding = [&] {
            std::string name;
            row >> name;
            return static_cast<u8>(std::ranges::find(kNames, name) - kNames.begin());
        };
        if (field == "button") {
            auto from = binding();
            auto to = binding();
            if (from >= kCount || to > kCount) {
                return std::unexpected{number};
            }
            profile.buttons_[from] = static_cast<Button>(to);
        } else if (field == "key" || field == "mouse") {
            auto bindings = field == "key" ? std::span<u8>{profile.keys_} : std::span<u8>{profile.mouse_};
            int code{};
            row >> code;
            auto to = binding();
            if (code <= 0 || static_cast<size_t>(code) >= bindings.size() || to >= kNames.size()) {
                return std::unexpected{number};
            }
            bindings[static_cast<size_t>(code)] = to;
        } else if (field == "left" || field == "right") {
            auto& [center, negative, positive, dead] = profile.sticks_[field == "right"];
            if (!(row >> center.x >> center.y >> negative.x >> negative.y >> positive.x >> positive.y >>
                  dead) ||
                !ValidAxis(center.x, negative.x, positive.x) ||
                !ValidAxis(center.y, negative.y, positive.y) || !(dead >= 0 && dead < 1)) {
                return std::unexpected{number};
            }
        } else if (field == "trigger") {
            if (!(row >> profile.threshold_) || !(profile.threshold_ > 0 && profile.threshold_ <= 1)) {
                return std::unexpected{number};
            }
        } else if (field == "sensitivity") {
            if (!(row >> profile.sensitivity_) || !(profile.sensitivity_ >= 0 && profile.sensitivity_ <= 1)) {
                return std::unexpected{number};
            }
        } else if (field == "swap_sticks") {
            if (!(row >> profile.swap_sticks_)) {
                return std::unexpected{number};
            }
        } else {
            return std::unexpected{number};
        }
        std::string extra;
        if (row >> extra) {
            return std::unexpected{number};
        }
    }
    return profile;
}

std::string Profile::Serialize() const {
    const Profile defaults;
    std::string text;
    for (u8 i = 0; i < kCount; ++i) {
        if (buttons_[i] != defaults.buttons_[i]) {
            text += std::format("button {} {}\n", kNames[i], kNames[std::to_underlying(buttons_[i])]);
        }
    }
    const auto bindings = [&](std::string_view type, const auto& values, const auto& initial) {
        for (size_t i = 0; i < values.size(); ++i) {
            if (values[i] != initial[i]) {
                text += std::format("{} {} {}\n", type, i, kNames[values[i]]);
            }
        }
    };
    bindings("key", keys_, defaults.keys_);
    bindings("mouse", mouse_, defaults.mouse_);
    for (size_t i = 0; i < 2; ++i) {
        const auto& [c, n, p, dead] = sticks_[i];
        text += std::format("{} {} {} {} {} {} {} {}\n", i ? "right" : "left", c.x, c.y, n.x, n.y, p.x, p.y,
                            dead);
    }
    return text + std::format("trigger {}\nsensitivity {}\nswap_sticks {:d}\n", threshold_, sensitivity_,
                              swap_sticks_);
}

void Profile::Apply(State& state, Kind source) const {
    for (size_t i = 0; i < 2; ++i) {
        auto& hand = state.hands[i];
        if (source == (i == 0 ? Kind::Right : Kind::Left)) {
            hand.stick = {};
            continue;
        }
        hand.stick = sticks_[i].Apply(hand.stick);
        if (hand.trigger >= threshold_) {
            state.buttons |= Mask(i ? Button::ZR : Button::ZL);
        }
    }
    if (swap_sticks_) {
        std::swap(state.hands[0].stick, state.hands[1].stick);
    }
    const auto raw = std::exchange(state.buttons, 0u);
    for (u8 i = 0; i < kCount; ++i) {
        if ((raw & (1u << i)) && buttons_[i] != Button::Count) {
            state.buttons |= Mask(buttons_[i]);
        }
    }
}

void Profile::ApplyDesktop(State& state, const DesktopState& desktop, Time now) const {
    std::bitset<kNames.size()> active;
    const auto held = [&](const auto& down, const auto& bindings) {
        for (size_t i = 0; i < down.size(); ++i) {
            if (down[i]) {
                active.set(bindings[i]);
            }
        }
    };
    held(desktop.keys, keys_);
    held(desktop.mouse, mouse_);
    state.buttons = static_cast<u32>(active.to_ulong()) & ((1u << kCount) - 1);
    state.hands[0].stick = {f32(active[kNone + 2]) - f32(active[kNone + 1]),
                            f32(active[kNone + 4]) - f32(active[kNone + 3])};
    state.hands[0].trigger = state.Pressed(Button::ZL) ? 1.f : 0.f;
    state.hands[1].trigger = state.Pressed(Button::ZR) ? 1.f : 0.f;
    if (now - desktop.moved < 30ms) {
        state.hands[1].stick = {desktop.movement.x * sensitivity_, desktop.movement.y * sensitivity_};
    } else if (desktop.movement != Stick{}) {
        state.at = std::max(state.at, desktop.moved + 30ms);
    }
    Apply(state);
}

} // namespace lichii::input
