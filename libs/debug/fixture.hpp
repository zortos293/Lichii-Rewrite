#pragma once

#include <string>
#include <vector>

#include "base/types.hpp"

namespace lichii::debug {

constexpr auto kTitle = "Synthetic P3 fixture";
constexpr unsigned kHeight = 720;

std::vector<u8> TestPattern(unsigned height);
std::string Base64(const std::vector<u8>& bytes);

} // namespace lichii::debug
