#pragma once

#include <array>
#include <span>

#include "base/types.hpp"

namespace lichii::mods {

struct ModuleKey {
    std::array<u8, 32> digest;
    bool operator==(const ModuleKey&) const = default;
};

ModuleKey IdentifyModule(std::span<const std::byte> executable);

} // namespace lichii::mods
