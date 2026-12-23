#pragma once

#include <cstdint>

namespace lichii::host::overlay {

struct Extent {
    std::uint32_t width;
    std::uint32_t height;
};

struct PremultipliedRgba8 {
    std::uint8_t red, green, blue, alpha;

    bool operator==(const PremultipliedRgba8&) const = default;
};

static_assert(sizeof(PremultipliedRgba8) == 4);

} // namespace lichii::host::overlay
