#pragma once

#include <source_location>

namespace lichii {

[[noreturn]] void AssertFailed(const char* condition,
                               std::source_location where = std::source_location::current());

} // namespace lichii

// Checked in every build. For broken invariants of ours, never for guest input.
#define LICHII_ASSERT(condition) ((condition) ? static_cast<void>(0) : ::lichii::AssertFailed(#condition))
