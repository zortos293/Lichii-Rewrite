#pragma once

#include <array>
#include <compare>
#include <expected>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>

#include "settings/store.hpp"

namespace lichii::mods {

struct Build {
    u64 title;
    std::array<u8, 32> build_id;
    auto operator<=>(const Build&) const = default;
};

struct Profile {
    std::string evidence;
    std::string credit;
    std::map<std::string, settings::Value> settings;
};

using Profiles = std::map<Build, Profile>;

std::expected<Profiles, std::string> ParseProfiles(std::string_view document);
std::expected<Profiles, std::string> ShippedProfiles();
std::expected<settings::Store, settings::Error> LoadSettings(const std::filesystem::path& user_root,
                                                             const Build& build, const Profiles& profiles);

} // namespace lichii::mods
