#pragma once

#include <span>

#include "base/types.hpp"

namespace lichii::os::loader {

bool DecodeZbic(std::span<const u8> stored, std::span<u8> output);

} // namespace lichii::os::loader
