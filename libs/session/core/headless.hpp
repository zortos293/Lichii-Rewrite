#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <string_view>

#include "session/message.hpp"

namespace lichii::session::headless {

inline constexpr u32 kRequest = 1;
inline constexpr auto kIdentify = R"({"method":"session.core"})";
inline constexpr auto kSelectGuest = R"({"method":"session.guest"})";
inline constexpr auto kSelectExeFs = R"({"method":"session.exefs"})";
inline constexpr auto kFake = R"({"core":"fake"})";
inline constexpr auto kReal = R"({"core":"real"})";
inline constexpr auto kPresented = R"({"event":"session.presented"})";
inline constexpr auto kFakeExit = R"({"method":"fake.exit"})";
inline constexpr u32 kCard = 2;
inline constexpr u32 kSimulation = 3;
inline constexpr std::string_view kModePrefix = R"({"method":"session.sd","mode_hex":")";
inline constexpr auto kReport = R"({"file":"report.jsonl"})";
inline constexpr auto kRelaunch = R"({"event":"amberlith.relaunch"})";
inline constexpr size_t kMaxMode = 1024;
inline constexpr size_t kMaxReport = 32 * 1024 * 1024;

std::optional<DebugRequest> ReadMode(const std::filesystem::path& root);
enum class RomFsKind { Image, Directory };
struct RomFsInput {
    std::filesystem::path path;
    RomFsKind kind;
};
DebugRequest RomFsRequest(std::string_view path, RomFsKind kind);
std::optional<RomFsInput> RomFsPath(std::string_view json);
bool WriteReport(const std::filesystem::path& root, std::span<const u8> bytes);

} // namespace lichii::session::headless
