#include "base/assert.hpp"

#include <cstdlib>

#include "base/log.hpp"

namespace lichii {

void AssertFailed(const char* condition, std::source_location where) {
    Log(LogLevel::Error, "assert", "{}:{}: {}", where.file_name(), where.line(), condition);
    std::abort();
}

} // namespace lichii
