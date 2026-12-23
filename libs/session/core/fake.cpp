#include "session/core/fake.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>

#include "base/version.hpp"

namespace lichii::session {

std::optional<Fatal> Fake::Load(const Boot& boot) {
    start_ = std::chrono::steady_clock::now();
    snapshot_.title_id = boot.title_id;
    snapshot_.lichii_version = kVersion;
    std::error_code error;
    std::filesystem::path path;
    try {
        path = std::u8string{boot.path.begin(), boot.path.end()};
    } catch (const std::filesystem::filesystem_error&) {
        return Fatal{FatalKind::CannotLoad, "Invalid file path", {}};
    }
    if (boot.path.contains('\0') || !std::filesystem::is_regular_file(path, error) ||
        std::ifstream{path, std::ios::binary}.peek() == std::char_traits<char>::eof()) {
        return Fatal{FatalKind::CannotLoad, "Expected a readable, nonempty file", {}};
    }
    return {};
}

bool Fake::Set(const SetSetting& setting) {
    if (setting.key.empty() || setting.value.empty()) {
        return false;
    }
    auto& settings = snapshot_.settings;
    const auto size = setting.key.size() + setting.value.size() + 8;
    if (auto it = std::ranges::find(settings, setting.key, &NamedValue::name); it != settings.end()) {
        if (settings_size_ - it->value.size() + setting.value.size() > kSettingsLimit) {
            return false;
        }
        settings_size_ = settings_size_ - it->value.size() + setting.value.size();
        it->value = setting.value;
    } else {
        if (settings_size_ + size > kSettingsLimit) {
            return false;
        }
        settings.push_back({setting.key, setting.value});
        settings_size_ += size;
    }
    return true;
}

FrameStats Fake::Frame() const {
    return {60, 60, 1, 1000.f / 60, 1000.f / 60, 0, 0};
}

SessionSnapshot Fake::Snapshot() {
    using namespace std::chrono;
    snapshot_.played_ms = static_cast<u64>(duration_cast<milliseconds>(steady_clock::now() - start_).count());
    return std::move(snapshot_);
}

} // namespace lichii::session
