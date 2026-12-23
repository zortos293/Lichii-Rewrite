#include "gpu/vk/device/quirks.hpp"

#include "base/log.hpp"

#include <algorithm>
#include <ranges>

namespace lichii::gpu::vk {
namespace {
#include "gpu/vk/device/quirks.inc"
}

std::string_view HostSystem() {
    return kSystem;
}

std::span<const Quirk> QuirkTable() {
    return kTable;
}

bool Quirk::Matches(const Driver& candidate) const {
    if (driver != candidate.id || !versions.Contains(candidate.version)) {
        return false;
    }
    if (systems != "any" &&
        !std::ranges::any_of(systems | std::views::split(std::string_view{", "}),
                             [&](auto os) { return std::string_view(os) == candidate.system; })) {
        return false;
    }
    return !devices[0].first || devices[0].Contains(candidate.device) ||
           (devices[1].first && devices[1].Contains(candidate.device));
}

Quirks::Quirks(const Driver& driver, Overrides ignore) {
    for (const auto& rule : kTable) {
        if (rule.Matches(driver)) {
            matches.push_back({&rule, std::ranges::contains(ignore, rule.key)});
        }
    }
}

bool Quirks::Applies(std::string_view key, Action action) const {
    return std::ranges::any_of(matches, [&](const Match& match) {
        return !match.ignored && match.rule->key == key && match.rule->action == action;
    });
}

void Quirks::Report(std::string_view device) const {
    for (const auto& [rule, ignored] : matches) {
        const auto action = rule->action == Action::Off    ? "off"
                            : rule->action == Action::Warn ? "warn"
                                                           : "prefer";
        Log(LogLevel::Info, "Vulkan", "{}: {} {} (ScarletNX line {}, upstream check: {}): {} [{}]", device,
            rule->key, ignored ? "overridden" : action, rule->line, rule->upstream_check, rule->reason,
            rule->source);
    }
}

} // namespace lichii::gpu::vk
