// SPDX-License-Identifier: GPL-3.0-or-later
// Optical cursor behavior from Lichii, src/common/joycon2link_optical.h.

#include "host/input/hub.hpp"

#include <algorithm>
#include <cmath>

namespace lichii::input {
namespace {
using namespace std::chrono_literals;

bool Valid(Band band) {
    return band.amplitude >= 0 && band.amplitude <= 1 && band.hz >= 0 && band.hz <= 4000;
}

i32 Delta(u16 from, u16 to) {
    return static_cast<i16>(to - from);
}

} // namespace

void State::Touch(Contact contact, bool down) {
    auto it = std::ranges::find_if(touches, [&](const auto& t) { return t && t->finger == contact.finger; });
    if (!down) {
        if (it != touches.end()) {
            it->reset();
        }
        return;
    }
    if (!(contact.x >= 0 && contact.x <= 1 && contact.y >= 0 && contact.y <= 1 && contact.pressure >= 0 &&
          contact.pressure <= 1)) {
        return;
    }
    if (it == touches.end()) {
        it = std::ranges::find_if(touches, [](const auto& t) { return !t; });
    }
    if (it != touches.end()) {
        *it = contact;
    }
}

Hub::Hub() {
    Attach(Kind::Desktop, "Keyboard and mouse", "desktop");
}

Id Hub::Attach(Kind kind, std::string name, std::string guid) {
    std::scoped_lock lock{mutex_};
    const Id id = kind == Kind::Desktop ? Id::Desktop : Id{next_++};
    pads_.try_emplace(id, Pad{{id, kind, std::move(name), std::move(guid)}, {.at = Clock::now()}});
    return id;
}

void Hub::Detach(Id id) {
    std::scoped_lock lock{mutex_};
    if (auto it = pads_.find(id); it != pads_.end() && id != Id::Desktop) {
        if (it->second.pair) {
            SplitLocked(*it->second.pair);
        }
        pads_.erase(it);
    }
}

void Hub::Publish(Id id, const State& sample) {
    std::scoped_lock lock{mutex_};
    auto it = pads_.find(id);
    if (it == pads_.end() || id == Id::Desktop) {
        return;
    }
    auto& pad = it->second;
    const auto output = pad.state.output;
    pad.state = sample;
    pad.state.output = output;
    const auto& mouse = sample.hands[pad.device.kind == Kind::Right].mouse;
    if (mouse) {
        if (pad.history.size() == 64) {
            pad.history.pop_front();
        }
        pad.history.push_back({++sequence_, sample.at, *mouse});
    }
}

std::vector<Device> Hub::Devices() const {
    std::scoped_lock lock{mutex_};
    std::vector<Device> devices;
    for (const auto& [id, pad] : pads_) {
        if (!pad.pair) {
            devices.push_back(pad.device);
        }
    }
    for (const auto& [id, hands] : pairs_) {
        devices.push_back({id, Kind::Pair, "Joy-Con pair",
                           pads_.at(hands[0]).device.guid + "+" + pads_.at(hands[1]).device.guid});
    }
    return devices;
}

std::optional<Id> Hub::Pair(Id left, Id right) {
    std::scoped_lock lock{mutex_};
    if (!pads_.contains(left) || !pads_.contains(right)) {
        return {};
    }
    auto& l = pads_.at(left);
    auto& r = pads_.at(right);
    if (l.device.kind != Kind::Left || r.device.kind != Kind::Right || l.pair || r.pair) {
        return {};
    }
    const Id id{next_++};
    pairs_[id] = {left, right};
    l.pair = r.pair = id;
    l.state.output = r.state.output = {};
    return id;
}

bool Hub::SplitLocked(Id pair) {
    auto it = pairs_.find(pair);
    if (it == pairs_.end()) {
        return false;
    }
    for (const auto id : it->second) {
        auto& pad = pads_.at(id);
        pad.pair.reset();
        pad.state.output = {};
    }
    pairs_.erase(it);
    return true;
}

bool Hub::Split(Id pair) {
    std::scoped_lock lock{mutex_};
    return SplitLocked(pair);
}

bool Hub::Configure(Id physical, Profile profile) {
    std::scoped_lock lock{mutex_};
    if (auto it = pads_.find(physical); it != pads_.end()) {
        it->second.profile = std::move(profile);
        return true;
    }
    return false;
}

std::optional<State> Hub::Read(Id id, Time now) const {
    std::scoped_lock lock{mutex_};
    const auto mapped = [&](const Pad& pad) {
        auto state = pad.state;
        if (pad.device.id == Id::Desktop) {
            pad.profile.ApplyDesktop(state, desktop_, now);
        } else {
            pad.profile.Apply(state, pad.device.kind);
        }
        return state;
    };
    if (const auto pair = pairs_.find(id); pair != pairs_.end()) {
        State left = mapped(pads_.at(pair->second[0]));
        const State right = mapped(pads_.at(pair->second[1]));
        left.at = std::max(left.at, right.at);
        left.buttons |= right.buttons;
        const auto stronger = [](Stick a, Stick b) {
            return a.x * a.x + a.y * a.y >= b.x * b.x + b.y * b.y ? a : b;
        };
        left.hands[0].stick = stronger(left.hands[0].stick, right.hands[0].stick);
        const auto right_stick = stronger(right.hands[1].stick, left.hands[1].stick);
        left.hands[1] = right.hands[1];
        left.hands[1].stick = right_stick;
        left.output.rumble[1] = right.output.rumble[1];
        return left;
    }
    auto it = pads_.find(id);
    if (it == pads_.end() || it->second.pair) {
        return {};
    }
    return mapped(it->second);
}

std::optional<Movement> Hub::ReadMouse(Id id, size_t hand, u64 cursor, Time now) const {
    if (hand > 1) {
        return {};
    }
    std::scoped_lock lock{mutex_};
    if (auto pair = pairs_.find(id); pair != pairs_.end()) {
        id = pair->second[hand];
    }
    auto it = pads_.find(id);
    if (it == pads_.end() || it->second.device.kind != (hand ? Kind::Right : Kind::Left)) {
        return {};
    }
    const auto& history = it->second.history;
    if (history.empty() || now - history.back().at >= 100ms) {
        return {};
    }
    const auto prev = std::ranges::find(history, cursor, &Sample::sequence);
    if (prev == history.end() || now - prev->at >= 100ms) {
        const auto& last = history.back();
        return Movement{last.sequence, last.at, last.value.on_surface};
    }
    auto next = prev;
    for (auto s = prev + 1; s != history.end(); ++s) {
        if (s->value.on_surface != prev->value.on_surface) {
            if (!prev->value.on_surface ||
                (prev->value.x == next->value.x && prev->value.y == next->value.y)) {
                next = s;
            }
            break;
        }
        const auto reverses = [&](auto axis) {
            return Delta(prev->value.*axis, next->value.*axis) * Delta(next->value.*axis, s->value.*axis) < 0;
        };
        if (s->value.on_surface && (reverses(&Optical::x) || reverses(&Optical::y))) {
            break;
        }
        next = s;
    }
    Movement result{next->sequence, next->at, next->value.on_surface};
    if (prev->value.on_surface && next->value.on_surface) {
        result.dx = Delta(prev->value.x, next->value.x);
        result.dy = Delta(prev->value.y, next->value.y);
    }
    return result;
}

bool Hub::SetOutput(Id id, const Output& output) {
    if (output.player >= 8 ||
        !std::ranges::all_of(output.rumble, [](Rumble r) { return Valid(r.low) && Valid(r.high); })) {
        return false;
    }
    std::scoped_lock lock{mutex_};
    if (auto pair = pairs_.find(id); pair != pairs_.end()) {
        for (size_t i = 0; i < 2; ++i) {
            auto& target = pads_.at(pair->second[i]).state.output;
            target = output;
            target.rumble[1 - i] = {};
        }
        return true;
    }
    auto it = pads_.find(id);
    if (it == pads_.end() || it->second.pair || id == Id::Desktop) {
        return false;
    }
    it->second.state.output = output;
    return true;
}

std::optional<Output> Hub::Requested(Id physical) const {
    std::scoped_lock lock{mutex_};
    if (const auto it = pads_.find(physical); it != pads_.end()) {
        return it->second.state.output;
    }
    return {};
}

void Hub::Key(u16 usage, bool down, Time at) {
    std::scoped_lock lock{mutex_};
    if (usage < desktop_.keys.size()) {
        desktop_.keys[usage] = down;
        pads_.at(Id::Desktop).state.at = at;
    }
}

void Hub::MouseButton(u8 button, bool down, Time at) {
    std::scoped_lock lock{mutex_};
    if (button < desktop_.mouse.size()) {
        desktop_.mouse[button] = down;
        pads_.at(Id::Desktop).state.at = at;
    }
}

void Hub::Move(f32 dx, f32 dy, Time at) {
    if (std::abs(dx) <= 1e6f && std::abs(dy) <= 1e6f) {
        std::scoped_lock lock{mutex_};
        desktop_.movement = {dx, -dy};
        desktop_.moved = pads_.at(Id::Desktop).state.at = at;
    }
}

void Hub::Touch(Contact contact, bool down, Time at) {
    std::scoped_lock lock{mutex_};
    auto& state = pads_.at(Id::Desktop).state;
    state.Touch(contact, down);
    state.at = at;
}

void Hub::ReleaseDesktop(Time at) {
    std::scoped_lock lock{mutex_};
    desktop_ = {};
    pads_.at(Id::Desktop).state = {.at = at};
}

} // namespace lichii::input
