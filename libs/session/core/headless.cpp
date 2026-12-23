#include "session/core/headless.hpp"

#include <format>
#include <fstream>

namespace lichii::session::headless {
namespace {

namespace fs = std::filesystem;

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
    std::string json{kModePrefix};
    for (const char byte : std::string_view{mode.data(), static_cast<size_t>(input.gcount())}) {
        std::format_to(std::back_inserter(json), "{:02x}", static_cast<u8>(byte));
    }
    json += R"("})";
    return DebugRequest{kCard, std::move(json)};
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
