#include "gpu/nvn/api/bindings.hpp"

#include <algorithm>

#include "base/unimplemented.hpp"

namespace lichii::gpu::nvn {

std::expected<Function, std::string> Resolve(std::string_view name) {
    const auto it = std::ranges::lower_bound(kNames, name);
    if (it == kNames.end() || *it != name) {
        Unimplemented(name);
        return std::unexpected(std::string{name});
    }
    return static_cast<Function>(it - kNames.begin());
}

} // namespace lichii::gpu::nvn
