#pragma once

#include <string>
#include <string_view>

#include "base/types.hpp"

namespace lichii::os {

// SVC and service result constants come from .results files, e.g. "os/kernel/kernel.results.hpp".
struct [[nodiscard]] Result {
    u32 raw = 0;

    static constexpr Result Make(u32 module, u32 description) { return {module | description << 9}; }

    constexpr bool Ok() const { return raw == 0; }
    constexpr u32 Module() const { return raw & 0x1FF; }
    constexpr u32 Description() const { return raw >> 9 & 0x1FFF; }

    bool operator==(const Result&) const = default;
};

inline constexpr Result kSuccess{};

// "InvalidHandle", or empty for a result that no .results file has.
std::string_view ResultName(Result result);

// As the console shows it, with its name: "2001-0114 InvalidHandle".
std::string Describe(Result result);

} // namespace lichii::os
