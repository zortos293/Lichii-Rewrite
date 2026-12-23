#include "os/kernel/result.hpp"

#include <format>

namespace lichii::os {

std::string Describe(Result result) {
    if (result.Ok()) {
        return "Success";
    }
    const std::string code = std::format("{:04}-{:04}", 2000 + result.Module(), result.Description());
    const std::string_view name = ResultName(result);
    return name.empty() ? code : std::format("{} {}", code, name);
}

} // namespace lichii::os
