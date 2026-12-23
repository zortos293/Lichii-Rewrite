#include "mods/profile.hpp"

#include <algorithm>
#include <charconv>
#include <format>
#include <optional>

#include <toml++/toml.hpp>

namespace lichii::mods {

namespace {

bool Hex(std::string_view text, auto& value) {
    const auto end = text.data() + text.size();
    const auto [ptr, error] = std::from_chars(text.data(), end, value, 16);
    return ptr == end && error == std::errc{};
}

std::optional<Build> ReadBuild(const toml::table& entry) {
    const auto title = entry["title"].value_exact<std::string_view>();
    auto id = entry["build_id"].value_exact<std::string_view>();
    Build build{};
    if (!title || title->size() != 16 || !Hex(*title, build.title) || build.title == 0 || !id ||
        id->size() != 2 * build.build_id.size()) {
        return {};
    }
    for (auto& byte : build.build_id) {
        if (!Hex(id->substr(0, 2), byte)) {
            return {};
        }
        id->remove_prefix(2);
    }
    if (std::ranges::all_of(build.build_id, [](u8 byte) { return byte == 0; })) {
        return {};
    }
    return build;
}

std::optional<settings::Value> ReadValue(const toml::node& node) {
    if (auto value = node.value_exact<bool>()) {
        return *value;
    }
    if (auto value = node.value_exact<i64>()) {
        return *value;
    }
    return node.value_exact<std::string>();
}

bool EvidenceLink(std::string_view link) {
    constexpr std::string_view scheme = "https://";
    if (!link.starts_with(scheme) || link.find_first_of(" \t\r\n") != std::string_view::npos) {
        return false;
    }
    link.remove_prefix(scheme.size());
    return !link.empty() && link.find_first_of("/?#:") != 0;
}

} // namespace

std::expected<Profiles, std::string> ParseProfiles(std::string_view document) {
    toml::table root;
    try {
        root = toml::parse(document);
    } catch (const toml::parse_error& error) {
        return std::unexpected(std::string(error.description()));
    }
    const auto* entries = root["profile"].as_array();
    if (root.size() != 1 || !entries) {
        return std::unexpected("expected a profile array");
    }
    Profiles profiles;
    for (std::size_t i = 0; i < entries->size(); ++i) {
        const auto* entry = entries->get_as<toml::table>(i);
        if (!entry || entry->size() != 5) {
            return std::unexpected(std::format("profile {}: missing or unexpected fields", i));
        }
        const auto build = ReadBuild(*entry);
        if (!build) {
            return std::unexpected(std::format("profile {}: invalid title or build ID", i));
        }
        const auto evidence = (*entry)["evidence"].value_exact<std::string_view>();
        const auto credit = (*entry)["credit"].value_exact<std::string_view>();
        if (!evidence || !EvidenceLink(*evidence) || !credit ||
            credit->find_first_not_of(" \t\r\n") == std::string_view::npos) {
            return std::unexpected(std::format("profile {}: expected an evidence link and credit", i));
        }
        const auto* values = (*entry)["settings"].as_table();
        if (!values || values->empty()) {
            return std::unexpected(std::format("profile {}: expected settings", i));
        }
        auto [it, inserted] = profiles.try_emplace(*build, std::string(*evidence), std::string(*credit));
        if (!inserted) {
            return std::unexpected(std::format("profile {}: duplicate title and build ID", i));
        }
        for (const auto& [key, node] : *values) {
            auto value = ReadValue(node);
            if (!value) {
                return std::unexpected(std::format("profile {}: invalid value for {}", i, key.str()));
            }
            it->second.settings.emplace(key.str(), std::move(*value));
        }
    }
    return profiles;
}

std::expected<Profiles, std::string> ShippedProfiles() {
    static constexpr unsigned char data[] = {
#embed "../../data/profiles/profiles.toml"
    };
    return ParseProfiles({reinterpret_cast<const char*>(data), sizeof(data)});
}

std::expected<settings::Store, settings::Error> LoadSettings(const std::filesystem::path& user_root,
                                                             const Build& build, const Profiles& profiles) {
    auto store = settings::Store::Load(user_root, build.title);
    const auto match = profiles.find(build);
    if (!store || match == profiles.end()) {
        return store;
    }
    for (const auto& [key, value] : match->second.settings) {
        auto result = store->Set(settings::Source::Profile, key, settings::ToToml(value));
        if (!result) {
            return std::unexpected(result.error());
        }
    }
    return store;
}

} // namespace lichii::mods
