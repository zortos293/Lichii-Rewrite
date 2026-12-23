#include "session/core/headless.hpp"

#include <charconv>
#include <format>
#include <fstream>

#include "session/desktop.hpp"

namespace lichii::session::headless {
namespace {

namespace fs = std::filesystem;
constexpr std::string_view kRomFsPrefix = homebrew::kRomFsPrefix;
constexpr std::string_view kDirectoryPrefix = R"({"method":"session.romfs_directory","path_hex":")";

DebugRequest HexRequest(u32 id, std::string_view prefix, std::string_view bytes) {
    std::string json{prefix};
    for (const char byte : bytes) {
        std::format_to(std::back_inserter(json), "{:02x}", static_cast<u8>(byte));
    }
    json += R"("})";
    return {id, std::move(json)};
}

bool FreshRoot(const fs::path& root) {
    std::error_code error;
    return fs::is_directory(fs::symlink_status(root, error)) &&
           fs::is_directory(fs::symlink_status(root / "amberlith", error)) &&
           fs::symlink_status(root / "amberlith/runs", error).type() == fs::file_type::not_found;
}

} // namespace

std::optional<DebugRequest> ReadMode(const fs::path& root) {
    const auto path = root / "amberlith/mode";
    std::error_code error;
    if (!FreshRoot(root) || !fs::is_regular_file(fs::symlink_status(path, error)) ||
        fs::hard_link_count(path, error) != 1) {
        return {};
    }
    std::ifstream input{path, std::ios::binary};
    std::array<char, kMaxMode + 1> mode;
    input.read(mode.data(), mode.size());
    if (!input.eof() || input.bad() || input.gcount() <= 0) {
        return {};
    }
    return HexRequest(kCard, kModePrefix, {mode.data(), static_cast<size_t>(input.gcount())});
}

DebugRequest RomFsRequest(std::string_view path, RomFsKind kind) {
    return HexRequest(homebrew::kRomFs, kind == RomFsKind::Directory ? kDirectoryPrefix : kRomFsPrefix, path);
}

std::optional<RomFsInput> RomFsPath(std::string_view json) {
    constexpr std::string_view suffix = R"("})";
    const bool directory = json.starts_with(kDirectoryPrefix);
    const auto prefix = directory ? kDirectoryPrefix : kRomFsPrefix;
    if (!json.starts_with(prefix) || !json.ends_with(suffix) ||
        json.size() <= prefix.size() + suffix.size()) {
        return {};
    }
    json.remove_prefix(prefix.size());
    json.remove_suffix(suffix.size());
    if (json.size() % 2 || json.size() > 2 * 32768) {
        return {};
    }
    std::u8string path;
    while (!json.empty()) {
        u8 byte{};
        const auto* end = json.data() + 2;
        const auto [next, error] = std::from_chars(json.data(), end, byte, 16);
        if (error != std::errc{} || next != end || !byte) {
            return {};
        }
        path.push_back(static_cast<char8_t>(byte));
        json.remove_prefix(2);
    }
    return RomFsInput{fs::path{path}, directory ? RomFsKind::Directory : RomFsKind::Image};
}

bool WriteReport(const fs::path& root, std::span<const u8> bytes) {
    const auto runs = root / "amberlith/runs";
    const auto run = runs / "21c75b5";
    std::error_code error;
    if (bytes.empty() || bytes.size() > kMaxReport || !FreshRoot(root) ||
        !fs::create_directory(runs, error) || !fs::create_directory(run, error)) {
        return false;
    }
    std::ofstream output{run / "report.jsonl", std::ios::binary | std::ios::noreplace};
    output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    output.close();
    return output.good();
}

} // namespace lichii::session::headless
