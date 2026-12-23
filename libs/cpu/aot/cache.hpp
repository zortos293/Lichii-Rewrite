#pragma once

#include <array>
#include <filesystem>
#include <span>
#include <vector>

#include "base/types.hpp"

namespace lichii::cpu::aot {

using Digest = std::array<u8, 32>;
using Images = std::vector<std::vector<u8>>;

Digest Checksum(std::span<const u8> bytes, std::span<const u8> prefix = {});

// One atomic snapshot per private title directory. One Zstandard frame per linked module.
class Cache {
public:
    static constexpr std::size_t kPackedLimit = 256 * 1024 * 1024;
    static constexpr std::size_t kImageLimit = 1024 * 1024 * 1024;

    static bool Exists(const std::filesystem::path& directory);
    Cache(const std::filesystem::path& directory, Digest key);
    Images Read(std::size_t count) const;
    bool Append(std::span<const u8> image);
    bool Commit() const;

private:
    std::filesystem::path path_;
    Digest key_;
    std::vector<u8> frames_;
    std::size_t decoded_{};
};

} // namespace lichii::cpu::aot
