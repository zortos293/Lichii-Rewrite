#include "session/core/input.hpp"

#include <algorithm>
#include <cmath>

#include "os/service/hid/register.hpp"

namespace lichii::session {
namespace {

os::input::Style PadStyle(input::Kind kind) {
    using enum input::Kind;
    using os::input::Style;
    switch (kind) {
    case Gamepad:
        return Style::FullKey;
    case Pair:
        return Style::JoyDual;
    case Left:
        return Style::JoyLeft;
    case Right:
        return Style::JoyRight;
    case Desktop:
        return Style::None;
    }
    std::unreachable();
}

u64 Buttons(const input::State& state) {
    using enum input::Button;
    struct Binding {
        input::Button button;
        unsigned bit;
    };
    constexpr Binding bindings[]{{A, 0},          {B, 1},       {X, 2},       {Y, 3},        {LeftStick, 4},
                                 {RightStick, 5}, {L, 6},       {R, 7},       {ZL, 8},       {ZR, 9},
                                 {Plus, 10},      {Minus, 11},  {Left, 12},   {Up, 13},      {Right, 14},
                                 {Down, 15},      {LeftSL, 24}, {LeftSR, 25}, {RightSL, 26}, {RightSR, 27}};
    u64 buttons{};
    for (const auto [button, bit] : bindings) {
        if (state.Pressed(button)) {
            buttons |= u64{1} << bit;
        }
    }
    return buttons;
}

os::input::Stick Stick(input::Stick stick) {
    const auto axis = [](f32 value) {
        return static_cast<i16>(std::lround(value * (value < 0 ? 32768.f : 32767.f)));
    };
    return {axis(stick.x), axis(stick.y)};
}

} // namespace

os::input::Frame Players::Sample(const input::Hub& hub) {
    const auto devices = hub.Devices();
    for (auto& slot : slots_) {
        if (slot && std::ranges::find(devices, *slot, &input::Device::id) == devices.end()) {
            slot.reset();
        }
    }
    os::input::Frame frame{};
    for (const auto& device : devices) {
        const auto style = PadStyle(device.kind);
        if (style == os::input::Style::None) {
            continue;
        }
        auto slot = std::ranges::find(slots_, std::optional{device.id});
        if (slot == slots_.end()) {
            slot = std::ranges::find(slots_, std::optional<input::Id>{});
            if (slot == slots_.end()) {
                continue;
            }
            *slot = device.id;
        }
        if (const auto state = hub.Read(device.id)) {
            frame.players[static_cast<size_t>(slot - slots_.begin())] = {
                style, Buttons(*state), Stick(state->hands[0].stick), Stick(state->hands[1].stick)};
        }
    }
    return frame;
}

Controllers::Controllers(os::service::ServiceRegistry& services)
    : publish_{os::service::hid::RegisterFeed(services)} {
    Tick();
}

void Controllers::Tick() {
    driver_.Pump();
    publish_(players_.Sample(hub_));
}

} // namespace lichii::session
