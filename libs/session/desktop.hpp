#pragma once

#include <string_view>

#include "session/message.hpp"

namespace lichii::session::homebrew {

inline constexpr u32 kSelect = 1;
inline constexpr auto kDesktop = R"({"method":"session.desktop"})";
inline constexpr auto kReal = R"({"core":"real"})";
inline constexpr u32 kCard = 2;
inline constexpr auto kModePrefix = R"({"method":"session.sd","mode_hex":")";
inline constexpr auto kReport = R"({"file":"report.jsonl"})";
inline constexpr auto kRelaunch = R"({"event":"amberlith.relaunch"})";

inline bool Supports(std::string_view key) {
    return key == "core.memory" || key == "audio.engine" || key == "audio.output_device" ||
           key == "audio.volume" || key == "audio.muted" || key == "audio.sound";
}

} // namespace lichii::session::homebrew
