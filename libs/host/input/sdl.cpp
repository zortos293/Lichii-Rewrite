// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-FileCopyrightText: 2018 Citra Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
// Lichii src/input_common/drivers/sdl_driver.cpp and helpers/rumble_mapping.cpp.

#include "host/input/sdl.hpp"

#include <algorithm>
#include <cmath>

#include <SDL3/SDL.h>

#include "base/log.hpp"

namespace lichii::input {
namespace {
using namespace std::chrono_literals;
using Gamepad = std::unique_ptr<SDL_Gamepad, decltype(&SDL_CloseGamepad)>;

Kind Identify(SDL_Gamepad* pad) {
    if (SDL_GetGamepadVendor(pad) == 0x057e) {
        switch (SDL_GetGamepadProduct(pad)) {
        case 0x2067:
        case 0x2006:
            return Kind::Left;
        case 0x2066:
        case 0x2007:
            return Kind::Right;
        }
    }
    switch (SDL_GetGamepadType(pad)) {
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
        return Kind::Left;
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
        return Kind::Right;
    default:
        return Kind::Gamepad;
    }
}

Battery Power(SDL_Gamepad* pad) {
    Battery battery;
    int percent = -1;
    switch (SDL_GetGamepadPowerInfo(pad, &percent)) {
    case SDL_POWERSTATE_NO_BATTERY:
        battery.power = Battery::Power::Wired;
        break;
    case SDL_POWERSTATE_ON_BATTERY:
        battery.power = Battery::Power::Discharging;
        break;
    case SDL_POWERSTATE_CHARGING:
        battery.power = Battery::Power::Charging;
        break;
    case SDL_POWERSTATE_CHARGED:
        battery.power = Battery::Power::Charged;
        break;
    default:
        break;
    }
    if (percent >= 0 && percent <= 100) {
        battery.percent = static_cast<u8>(percent);
    }
    return battery;
}

State Sample(SDL_Gamepad* pad, Kind kind) {
    State state{.at = Clock::now()};
    constexpr std::array buttons{
        Button::B,       Button::A,         Button::Y,          Button::X,       Button::Minus, Button::Home,
        Button::Plus,    Button::LeftStick, Button::RightStick, Button::L,       Button::R,     Button::Up,
        Button::Down,    Button::Left,      Button::Right,      Button::Capture, Button::GR,    Button::GL,
        Button::RightSL, Button::LeftSR,    Button::Touchpad,   Button::C};
    static_assert(buttons.size() == SDL_GAMEPAD_BUTTON_MISC2 + 1);
    for (size_t i = 0; i < buttons.size(); ++i) {
        if (!SDL_GetGamepadButton(pad, static_cast<SDL_GamepadButton>(i))) {
            continue;
        }
        Button button = buttons[i];
        if (kind == Kind::Left && button == Button::GL) {
            button = Button::LeftSL;
        } else if (kind == Kind::Right && button == Button::GR) {
            button = Button::RightSR;
        }
        state.buttons |= Mask(button);
    }
    const auto axis = [pad](SDL_GamepadAxis a) {
        const auto x = SDL_GetGamepadAxis(pad, a);
        return x / (x < 0 ? 32768.f : 32767.f);
    };
    state.hands[0].stick = {axis(SDL_GAMEPAD_AXIS_LEFTX), -axis(SDL_GAMEPAD_AXIS_LEFTY)};
    state.hands[1].stick = {axis(SDL_GAMEPAD_AXIS_RIGHTX), -axis(SDL_GAMEPAD_AXIS_RIGHTY)};
    state.hands[0].trigger = std::max(0.f, axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER));
    state.hands[1].trigger = std::max(0.f, axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER));
    auto& hand = state.hands[kind == Kind::Right];
    hand.battery = Power(pad);
    Motion motion{state.at};
    const bool accel = SDL_GamepadSensorEnabled(pad, SDL_SENSOR_ACCEL) &&
                       SDL_GetGamepadSensorData(pad, SDL_SENSOR_ACCEL, motion.acceleration.data(), 3);
    const bool gyro = SDL_GamepadSensorEnabled(pad, SDL_SENSOR_GYRO) &&
                      SDL_GetGamepadSensorData(pad, SDL_SENSOR_GYRO, motion.gyro.data(), 3);
    const auto finite = [](f32 x) { return std::isfinite(x); };
    if ((accel || gyro) && std::ranges::all_of(motion.acceleration, finite) &&
        std::ranges::all_of(motion.gyro, finite)) {
        hand.motion = motion;
    }
    for (int p = 0; p < SDL_GetNumGamepadTouchpads(pad); ++p) {
        for (int f = 0; f < SDL_GetNumGamepadTouchpadFingers(pad, p); ++f) {
            bool down{};
            Contact contact{(static_cast<u64>(p) << 32) | static_cast<u32>(f), 0, 0, 0};
            if (SDL_GetGamepadTouchpadFinger(pad, p, f, &down, &contact.x, &contact.y, &contact.pressure) &&
                down) {
                state.Touch(contact, true);
            }
        }
    }
    return state;
}

void Vibrate(SDL_Gamepad* pad, const Output& output) {
    f32 heavy{}, light{};
    for (const auto& side : output.rumble) {
        f32 low{}, high{};
        for (auto band : {side.low, side.high}) {
            const auto share = std::clamp(std::log2(std::max(120.f, band.hz) / 120.f) / 2, 0.f, 1.f);
            low += band.amplitude * (1 - share);
            high += band.amplitude * share;
        }
        heavy = std::max(heavy, low);
        light = std::max(light, high);
    }
    const auto strength = [](f32 v) { return static_cast<u16>(std::min(v, 1.f) * 65535); };
    SDL_RumbleGamepad(pad, strength(heavy), strength(light), 2000);
}

void Desktop(Hub& hub) {
    const auto drain = [](u32 first, u32 last, auto consume) {
        std::array<SDL_Event, 64> events;
        for (int batch = 0; batch < 8; ++batch) {
            const int count = SDL_PeepEvents(events.data(), 64, SDL_GETEVENT, first, last);
            for (int i = 0; i < count; ++i) {
                consume(events[static_cast<size_t>(i)], Clock::now());
            }
            if (count < 64) {
                break;
            }
        }
    };
    drain(SDL_EVENT_KEY_DOWN, SDL_EVENT_KEY_UP, [&](const SDL_Event& e, Time at) {
        if (e.key.scancode > 0 && e.key.scancode < 256) {
            hub.Key(static_cast<u16>(e.key.scancode), e.key.down, at);
        }
    });
    Stick movement{};
    drain(SDL_EVENT_MOUSE_MOTION, SDL_EVENT_MOUSE_BUTTON_UP, [&](const SDL_Event& e, Time at) {
        if (e.type == SDL_EVENT_MOUSE_MOTION) {
            if (e.motion.which != SDL_TOUCH_MOUSEID) {
                movement.x += e.motion.xrel;
                movement.y += e.motion.yrel;
            }
        } else if (e.button.which != SDL_TOUCH_MOUSEID) {
            hub.MouseButton(e.button.button, e.button.down, at);
        }
    });
    if (movement != Stick{}) {
        hub.Move(movement.x, movement.y, Clock::now());
    }
    drain(SDL_EVENT_FINGER_DOWN, SDL_EVENT_FINGER_CANCELED, [&](const SDL_Event& e, Time at) {
        const auto& finger = e.tfinger;
        if (finger.touchID != SDL_MOUSE_TOUCHID) {
            hub.Touch({finger.fingerID, finger.x, finger.y, finger.pressure},
                      e.type == SDL_EVENT_FINGER_DOWN || e.type == SDL_EVENT_FINGER_MOTION, at);
        }
    });
    drain(SDL_EVENT_WINDOW_FOCUS_LOST, SDL_EVENT_WINDOW_FOCUS_LOST,
          [&](const SDL_Event&, Time at) { hub.ReleaseDesktop(at); });
}
} // namespace

struct Sdl::Impl {
    struct Slot {
        Gamepad handle;
        Id id;
        Kind kind;
        Output last{};
        Time refresh{};
    };
    explicit Impl(Hub& target) : hub{target} {}
    Hub& hub;
    std::map<SDL_JoystickID, Slot> slots;

    void Open(SDL_JoystickID instance) {
        Gamepad handle{SDL_OpenGamepad(instance), SDL_CloseGamepad};
        if (!handle) {
            return;
        }
        auto* pad = handle.get();
        for (auto sensor : {SDL_SENSOR_ACCEL, SDL_SENSOR_GYRO}) {
            if (SDL_GamepadHasSensor(pad, sensor)) {
                SDL_SetGamepadSensorEnabled(pad, sensor, true);
            }
        }
        const Kind kind = Identify(pad);
        char guid[33]{};
        SDL_GUIDToString(SDL_GetGamepadGUIDForID(instance), guid, sizeof(guid));
        const char* name = SDL_GetGamepadName(pad);
        const auto id = hub.Attach(kind, name ? name : "Gamepad", guid);
        slots.emplace(instance, Slot{std::move(handle), id, kind});
    }

    void Update(Slot& slot) {
        auto* pad = slot.handle.get();
        hub.Publish(slot.id, Sample(pad, slot.kind));
        const auto request = hub.Requested(slot.id);
        if (!request) {
            return;
        }
        const auto& out = *request;
        if (out.player != slot.last.player) {
            SDL_SetGamepadPlayerIndex(pad, out.player ? static_cast<int>(*out.player) : -1);
        }
        if (out.rgb != slot.last.rgb) {
            const auto [r, g, b] = out.rgb.value_or(std::array<u8, 3>{});
            SDL_SetGamepadLED(pad, r, g, b);
        }
        const bool playing = !out.rumble[0].Silent() || !out.rumble[1].Silent();
        if (out.rumble != slot.last.rumble || (playing && Clock::now() >= slot.refresh)) {
            Vibrate(pad, out);
            slot.refresh = Clock::now() + 1s;
        }
        slot.last = out;
    }
};

Sdl::Sdl(Hub& hub) {
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_COMBINE_JOY_CONS, "0");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_VERTICAL_JOY_CONS, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_ENHANCED_REPORTS, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
        Log(LogLevel::Error, "input", "SDL initialization: {}", SDL_GetError());
        return;
    }
    impl_ = std::make_unique<Impl>(hub);
    Pump();
}

Sdl::~Sdl() {
    if (impl_) {
        for (auto& [instance, slot] : impl_->slots) {
            if (!slot.last.rumble[0].Silent() || !slot.last.rumble[1].Silent()) {
                SDL_RumbleGamepad(slot.handle.get(), 0, 0, 0);
            }
            impl_->hub.Detach(slot.id);
        }
        impl_->hub.ReleaseDesktop(Clock::now());
        impl_.reset();
        SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    }
}

void Sdl::Pump() {
    if (!impl_) {
        return;
    }
    SDL_PumpEvents();
    Desktop(impl_->hub);
    SDL_FlushEvents(SDL_EVENT_JOYSTICK_AXIS_MOTION, SDL_EVENT_GAMEPAD_STEAM_HANDLE_UPDATED);
    std::erase_if(impl_->slots, [&](const auto& entry) {
        const auto& slot = entry.second;
        if (SDL_GamepadConnected(slot.handle.get())) {
            return false;
        }
        impl_->hub.Detach(slot.id);
        return true;
    });
    int count{};
    auto* pads = SDL_GetGamepads(&count);
    for (int i = 0; pads && i < count; ++i) {
        if (!impl_->slots.contains(pads[i])) {
            impl_->Open(pads[i]);
        }
    }
    SDL_free(pads);
    for (auto& [instance, slot] : impl_->slots) {
        impl_->Update(slot);
    }
}

} // namespace lichii::input
