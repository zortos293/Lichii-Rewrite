#pragma once

#include "base/types.hpp"

#include <vulkan/vulkan_core.h>

#include <span>
#include <string_view>
#include <vector>

namespace lichii::gpu::vk {

enum class Action : u8 { Off, Warn, Prefer };

struct Range {
    u32 first{}, last{};
    bool Contains(u32 value) const { return first <= value && value <= last; }
};

struct Driver {
    VkDriverId id;
    u32 version;
    u32 device;
    std::string_view system;
};

struct Quirk {
    u32 line;
    std::string_view key;
    Action action;
    VkDriverId driver;
    Range versions;
    std::string_view systems;
    Range devices[2];
    std::string_view reason, source, retest, upstream_check;

    bool Matches(const Driver& candidate) const;
};

using Overrides = std::span<const std::string_view>;

std::string_view HostSystem();
std::span<const Quirk> QuirkTable();

class Quirks {
public:
    Quirks() = default;
    Quirks(const Driver& driver, Overrides ignore);
    bool Applies(std::string_view key, Action action = Action::Off) const;
    void Report(std::string_view device) const;

private:
    struct Match {
        const Quirk* rule;
        bool ignored;
    };
    std::vector<Match> matches;
};

} // namespace lichii::gpu::vk
