#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "base/types.hpp"

namespace lichii {

struct UnimplementedCall {
    std::string name;
    u64 count;

    bool operator==(const UnimplementedCall&) const = default;
};

// Every guest call that we do not implement reports itself here, by its full name.
// The first call is logged and all of them are counted.
void Unimplemented(std::string_view name);

// Sorted by name.
std::vector<UnimplementedCall> UnimplementedCalls();

} // namespace lichii
