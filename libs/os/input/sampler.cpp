// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2025 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2023 yuzu Emulator Project (GPL-2.0-or-later)
// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project (GPL-2.0-or-later)
// Layout and sampling adapted from ScarletNX e1ceb81 src/nx/hle/services/hid_layout.h and hid.c.
#include "os/input/sampler.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <utility>

namespace lichii::os::input {
namespace {

struct State {
    u64 number;
    u64 buttons{};
    i32 lx{}, ly{}, rx{}, ry{};
    u32 attributes{};
    u32 reserved{};
};

struct Contact {
    u64 delta{};
    u32 attributes{}, finger{}, x{}, y{}, width{}, height{}, rotation{}, reserved{};
};

struct Screen {
    u64 number;
    u32 count{}, reserved{};
    std::array<Contact, 16> contacts{};
};

template <class T>
struct Ring {
    struct Entry {
        u64 stamp;
        std::array<u64, sizeof(T) / sizeof(u64)> words;
    };
    u64 unused, capacity = 17, tail, count;
    std::array<Entry, 17> entries;

    void Push(const T& value) {
        auto& entry = entries[value.number % entries.size()];
        const auto words = std::bit_cast<decltype(entry.words)>(value);
        const std::atomic_ref stamp{entry.stamp};
        stamp.store((value.number << 1) | 1, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        for (std::size_t i = 0; i < words.size(); ++i) {
            std::atomic_ref{entry.words[i]}.store(words[i], std::memory_order_relaxed);
        }
        stamp.store(value.number << 1, std::memory_order_release);
        std::atomic_ref{tail}.store(value.number % entries.size(), std::memory_order_release);
        std::atomic_ref{count}.store(std::min<u64>(value.number, entries.size() - 1),
                                     std::memory_order_release);
    }
};

struct Slot {
    u32 style, assignment;
    u32 full_color = 2;
    std::array<u32, 2> full_palette;
    u32 joy_color = 2;
    std::array<u32, 4> joy_palette;
    std::array<Ring<State>, 7> rings;
    std::array<u8, 6 * 0x708> sensors;
    u32 device;
    std::array<u8, 0x5000 - 0x418c> rest;
};

static_assert(sizeof(State) == 0x28 && offsetof(State, attributes) == 0x20);
static_assert(sizeof(Ring<State>::Entry) == 0x30 && sizeof(Ring<State>) == 0x350);
static_assert(offsetof(Ring<State>, tail) == 0x10 && offsetof(Ring<State>, entries) == 0x20);
static_assert(sizeof(Contact) == 0x28 && sizeof(Screen) == 0x290 && sizeof(Ring<Screen>) == 0x2c38);
static_assert(offsetof(Slot, rings) == 0x28 && offsetof(Slot, device) == 0x4188);
static_assert(sizeof(Slot) == 0x5000);

u64 Directions(Stick stick) {
    constexpr i32 kPress = 0x4000;
    return (stick.x < -kPress ? 1u : 0u) | (stick.y > kPress ? 2u : 0u) | (stick.x > kPress ? 4u : 0u) |
           (stick.y < -kPress ? 8u : 0u);
}

struct Connection {
    u32 device;
    u32 attributes;
};

Connection Describe(Style style) {
    switch (style) {
    case Style::FullKey:
        return {1, 1};
    case Style::Handheld:
        return {12, 63};
    case Style::JoyDual:
        return {48, 21};
    case Style::JoyLeft:
        return {16, 5};
    case Style::JoyRight:
        return {32, 17};
    case Style::None:
        return {};
    }
    return {};
}

bool Update(Slot& slot, Pad pad, u64 number) {
    const auto style = std::to_underlying(pad.style);
    const auto [device, attributes] = Describe(pad.style);
    const auto left = pad.style == Style::JoyRight ? Stick{} : pad.left;
    const auto right = pad.style == Style::JoyLeft ? Stick{} : pad.right;
    const auto buttons = (pad.buttons & 0x0f00ffff) | (Directions(left) << 16) | (Directions(right) << 20);
    const State state{number, buttons, left.x, left.y, right.x, right.y, attributes, 0};
    const State empty{.number = number};
    for (std::size_t i = 0; i < slot.rings.size(); ++i) {
        const bool matches = style == (1u << i) || (i == 0 && pad.style == Style::Handheld) || i == 6;
        slot.rings[i].Push(style && matches ? state : empty);
    }
    if (style == slot.style) {
        return false;
    }
    std::atomic_ref{slot.assignment}.store(pad.style == Style::JoyLeft || pad.style == Style::JoyRight);
    std::atomic_ref{slot.device}.store(device);
    std::atomic_ref{slot.full_color}.store(style ? 0u : 2u);
    std::atomic_ref{slot.joy_color}.store(style > 1 ? 0u : 2u);
    std::atomic_ref{slot.style}.store(style, std::memory_order_release);
    return true;
}

} // namespace

struct Layout {
    std::array<u8, 0x400> debug;
    Ring<Screen> screen;
    std::array<u8, 0x9a00 - 0x400 - sizeof(screen)> other;
    std::array<Slot, Sampler::kSlots> slots;
    std::array<u8, 0x40000 - 0x3ba00> rest;
};
static_assert(offsetof(Layout, screen) == 0x400 && offsetof(Layout, slots) == 0x9a00);
static_assert(sizeof(Layout) == Sampler::kSize);

Sampler::Sampler(SharedMemory& memory)
    : layout_(*std::construct_at(reinterpret_cast<Layout*>(memory.Bytes().data()))) {
    for (auto& event : changes) {
        event = MakeRef<Event>();
        event->Signal();
    }
}

void Sampler::Publish(const Frame& frame) {
    ++sample_;
    for (std::size_t i = 0; i < kSlots; ++i) {
        Pad pad;
        if (active && ids[i]) {
            if (i < frame.players.size() && frame.players[i].style != Style::Handheld) {
                pad = frame.players[i];
            } else if (i == 8 && frame.handheld.style == Style::Handheld) {
                pad = frame.handheld;
            }
        }
        if (!(styles & std::to_underlying(pad.style))) {
            pad = {};
        }
        if (Update(layout_.slots[i], pad, sample_)) {
            changes[i]->Signal();
        }
    }
    const auto touch = touch_active ? frame.touch : std::nullopt;
    Screen screen{.number = sample_};
    if (touch || previous_touch_) {
        const auto position = touch ? *touch : *previous_touch_;
        screen.count = 1;
        screen.contacts[0] = {.attributes = !touch             ? 2u
                                            : !previous_touch_ ? 1u
                                                               : 0u,
                              .x = std::min(position.x, 1279u),
                              .y = std::min(position.y, 719u),
                              .width = 10,
                              .height = 10};
    }
    previous_touch_ = touch;
    layout_.screen.Push(screen);
}

} // namespace lichii::os::input
