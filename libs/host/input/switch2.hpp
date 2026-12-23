// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <span>
#include <vector>

#include "host/input/state.hpp"

namespace lichii::input::switch2 {

using Bytes = std::span<const u8>;
using Packet = std::vector<u8>;
constexpr std::array<u32, 5> kCalibration{0x13040, 0x13080, 0x130c0, 0x1fc040, 0x1fc080};

std::optional<Kind> Identify(Bytes manufacturer);
Packet ReadFlash(u32 address);
Packet Features(Kind kind, bool enable);
Packet Player(std::optional<u8> player);
Packet Vibration(Kind kind, u8 sequence, const Output& output);

class Decoder {
public:
    explicit Decoder(Kind kind) : kind_{kind} {}
    bool Reply(Bytes request, Bytes response);
    std::optional<State> Input(Bytes report, Time at);

private:
    struct StickRange {
        Stick center{2048, 2048}, positive{2047, 2047}, negative{2048, 2048};
    };
    Kind kind_;
    std::array<StickRange, 2> ranges_{};
    Vector bias_{};
    std::optional<u32> counter_;
    std::optional<u32> first_tick_;
    Time start_{};
    std::optional<f32> coefficient_;
};

} // namespace lichii::input::switch2
