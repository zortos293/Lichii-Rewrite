// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
// Lichii helpers/switch2_protocol.cpp, based on Valve's SDL HIDAPI Switch 2 driver (zlib).

#include "host/input/switch2.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

namespace lichii::input::switch2 {
namespace {

u16 Word(Bytes data, size_t offset) {
    return static_cast<u16>(data[offset] | data[offset + 1] << 8);
}

u32 Dword(Bytes data, size_t offset) {
    return Word(data, offset) | (u32{Word(data, offset + 2)} << 16);
}

Stick Packed(Bytes data, size_t offset) {
    return {static_cast<f32>(Word(data, offset) & 0xfff), static_cast<f32>(Word(data, offset + 1) >> 4)};
}

void Motor(std::span<u8> block, u8 sequence, Rumble rumble) {
    // RenHDrum nintendo2/pro2.rs: 96 steps/octave from 10 Hz. Limit drive as in SDL.
    const auto frequency = [](Band band) {
        return static_cast<u32>(
            std::clamp(std::round(96 * std::log2(std::max(10.f, band.hz) / 10)), 0.f, 511.f));
    };
    const auto amplitude = [](Band band) {
        return static_cast<u32>(std::round(std::clamp(band.amplitude, 0.f, 1.f) * 450));
    };
    const u64 sample = frequency(rumble.high) | (amplitude(rumble.high) << 10) |
                       (frequency(rumble.low) << 20) | (u64{amplitude(rumble.low)} << 30);
    block[0] = static_cast<u8>(0x50 | (sequence & 15));
    for (size_t i = 0; i < 5; ++i) {
        block[i + 1] = static_cast<u8>(sample >> (8 * i));
    }
}

} // namespace

std::optional<Kind> Identify(Bytes data) {
    if (data.size() < 16 || Word(data, 3) != 0x057e ||
        !std::ranges::all_of(data.subspan(10, 6), [](u8 host) { return host == 0; })) {
        return {};
    }
    switch (Word(data, 5)) {
    case 0x2067:
        return Kind::Left;
    case 0x2066:
        return Kind::Right;
    case 0x2069:
        return Kind::Gamepad;
    default:
        return {};
    }
}

Packet ReadFlash(u32 address) {
    return {2,
            0x91,
            1,
            4,
            0,
            8,
            0,
            0,
            0x40,
            0x7e,
            0,
            0,
            static_cast<u8>(address),
            static_cast<u8>(address >> 8),
            static_cast<u8>(address >> 16),
            static_cast<u8>(address >> 24)};
}

Packet Features(Kind kind, bool enable) {
    // Joy-Con uses bit 4 for the optical sensor; Pro uses bit 3.
    return {0x0c,
            0x91,
            1,
            static_cast<u8>(enable ? 4 : 2),
            0,
            4,
            0,
            0,
            static_cast<u8>(kind == Kind::Gamepad ? 0x2f : 0x37),
            0,
            0,
            0};
}

Packet Player(std::optional<u8> player) {
    constexpr std::array<u8, 8> pattern{1, 3, 7, 15, 9, 5, 13, 6};
    Packet packet{9, 0x91, 1, 7, 0, 8, 0, 0};
    packet.resize(16);
    if (player && *player < pattern.size()) {
        packet[8] = pattern[*player];
    }
    return packet;
}

Packet Vibration(Kind kind, u8 sequence, const Output& output) {
    Packet packet(kind == Kind::Gamepad ? 33 : 17);
    Motor(std::span{packet}.subspan(1, 16), sequence, output.rumble[kind == Kind::Right]);
    if (kind == Kind::Gamepad) {
        Motor(std::span{packet}.subspan(17, 16), sequence, output.rumble[1]);
    }
    return packet;
}

bool Decoder::Reply(Bytes request, Bytes response) {
    if (response.size() >= 22 && std::ranges::all_of(response.first(14), [](u8 v) { return !v; })) {
        response = response.subspan(14);
    }
    if (request.size() < 8 || response.size() < 8 || response[0] != request[0] || response[1] != 1 ||
        response[3] != request[3]) {
        return false;
    }
    if (request[0] != 2) {
        return request[0] == 0x0c && response.size() >= 12;
    }
    if (request.size() != 16 || response.size() < 80 || response[8] != 64 ||
        Dword(request, 12) != Dword(response, 12)) {
        return false;
    }
    const auto address = Dword(request, 12);
    const auto block = response.subspan(16, 64);
    if (address == kCalibration[0]) {
        Vector candidate;
        for (size_t i = 0; i < 3; ++i) {
            candidate[i] = std::bit_cast<f32>(Dword(block, 4 + i * 4));
            if (!(std::abs(candidate[i]) <= 40)) {
                return false;
            }
        }
        bias_ = candidate;
        return true;
    }
    if (!std::ranges::contains(kCalibration, address)) {
        return false;
    }
    const bool user = address == kCalibration[3] || address == kCalibration[4];
    if (user && Word(block, 0) != 0xa1b2) {
        return true;
    }
    const auto data = block.subspan(user ? 2 : 0x28, 9);
    const auto center = Packed(data, 0), positive = Packed(data, 3), negative = Packed(data, 6);
    if (center.x > 0 && center.x < 4095 && center.y > 0 && center.y < 4095 && positive.x > 0 &&
        positive.y > 0 && negative.x > 0 && negative.y > 0) {
        ranges_[address == kCalibration[2] || address == kCalibration[4]] = {center, positive, negative};
    }
    return true;
}

std::optional<State> Decoder::Input(Bytes report, Time at) {
    if (report.size() != 63) {
        return {};
    }
    const u32 count = Dword(report, 0);
    if (counter_ && static_cast<i32>(count - *counter_) <= 0) {
        return {};
    }
    counter_ = count;
    State state{.at = at};
    const u32 buttons = Dword(report, 4);
    // Report 05 has one reserved bit at 15. The top two controls are GR and GL.
    const u32 relevant = buttons & (kind_ == Kind::Left    ? 0x02ff2900u
                                    : kind_ == Kind::Right ? 0x010056ffu
                                                           : 0x03ff7fffu);
    state.buttons = (relevant & 0x7fff) | ((relevant >> 1) & 0x1ff8000);
    for (size_t i = 0; i < 2; ++i) {
        if (kind_ != Kind::Gamepad && i != (kind_ == Kind::Right)) {
            continue;
        }
        const auto raw = Packed(report, 10 + i * 3);
        const auto& [center, pos, neg] = ranges_[kind_ == Kind::Gamepad ? i : 0];
        const auto axis = [](f32 value, f32 neutral, f32 above, f32 below) {
            return std::clamp((value - neutral) / (value < neutral ? below : above), -1.f, 1.f);
        };
        state.hands[i].stick = {axis(raw.x, center.x, pos.x, neg.x), axis(raw.y, center.y, pos.y, neg.y)};
        state.hands[i].trigger = state.Pressed(i ? Button::ZR : Button::ZL) ? 1.f : 0.f;
    }
    auto& hand = state.hands[kind_ == Kind::Right];
    hand.battery.millivolts = Word(report, 31);
    if (kind_ != Kind::Gamepad) {
        // joycon2cpp JoyConDecoder.cpp: zero means unavailable, >0xf0 indicates lift-off.
        hand.mouse = Optical{Word(report, 16), Word(report, 18), report[20] != 0 && report[20] <= 0xf0};
    }
    const auto tick = Dword(report, 42);
    if (tick) {
        if (!first_tick_) {
            first_tick_ = tick;
            start_ = at;
        } else if (!coefficient_ && at - start_ >= std::chrono::seconds{1}) {
            const auto elapsed = std::chrono::duration<f64>(at - start_).count();
            const auto rate = (tick - *first_tick_) / elapsed;
            coefficient_ = rate > 0 && (rate < 900000 || rate >= 1100000) ? 40.f : 34.8f;
        }
        const auto value = [&](size_t offset) {
            return static_cast<f32>(static_cast<i16>(Word(report, offset)));
        };
        const auto gyro = [&](size_t i) {
            return value(54 + 2 * i) * coefficient_.value_or(34.8f) / 32767 - bias_[i];
        };
        constexpr f32 scale = 9.80665f * 8 / 32767;
        hand.motion = Motion{
            at, {value(48) * scale, value(52) * scale, -value(50) * scale}, {gyro(0), gyro(2), -gyro(1)}};
    }
    return state;
}

} // namespace lichii::input::switch2
