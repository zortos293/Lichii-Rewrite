#pragma once

#include <vector>

#include "os/kernel/memory/memory.hpp"

namespace lichii::os::loader {

std::vector<u64> Entries(const memory::Arena& arena, memory::Region image, u64 text_size, u64 symbols,
                         u64 length);

} // namespace lichii::os::loader
