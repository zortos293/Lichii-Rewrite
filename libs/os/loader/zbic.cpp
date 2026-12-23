// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors

#include "os/loader/zbic.hpp"

#include <array>
#include <bit>
#include <cstddef>

namespace lichii::os::loader {
namespace {

class Digits {
public:
    explicit Digits(std::span<const u8> bytes) : bytes_(bytes) { Fill(); }

    u32 Take(u32 radix) {
        auto digit = static_cast<u32>(value_ % radix);
        value_ /= radix;
        Fill();
        return digit;
    }

    bool Finished() const { return bytes_.empty(); }

private:
    void Fill() {
        while (value_ < (u64{1} << 40) && !bytes_.empty()) {
            value_ = (value_ << 8) | bytes_.back();
            bytes_ = bytes_.first(bytes_.size() - 1);
        }
    }

    std::span<const u8> bytes_;
    u64 value_ = 0;
};

// ZBIC stores cumulative counts in midpoint, right, left order (ScarletNX, zbic.c).
void Interpolate(Digits& digits, std::span<u32> values) {
    if (values.size() <= 2) {
        return;
    }
    const auto middle = values.size() / 2;
    values[middle] = values.front() + digits.Take(values.back() - values.front() + 1);
    Interpolate(digits, values.subspan(middle));
    Interpolate(digits, values.first(middle + 1));
}

} // namespace

extern "C" std::size_t LichiiReadCounts(short* counts, unsigned* maximum, unsigned* log, const void* source,
                                        std::size_t size) {
    constexpr auto kCorrupt = static_cast<std::size_t>(-1);
    const auto* header = static_cast<const u8*>(source);
    if (size == 0 || (header[0] & 127u) >= size) {
        return kCorrupt;
    }
    const auto length = header[0] & 127u;
    const u32 bias = header[0] >> 7;
    Digits digits{{header + 1, length}};
    const auto last = digits.Take(52) + 1;
    if (last > *maximum) {
        return kCorrupt;
    }
    const auto table_log = digits.Take(8) + 5;
    auto remaining = 1u << table_log;
    const auto end = std::bit_ceil(last + 1);
    std::array<u32, 65> cumulative{};
    cumulative[end] = digits.Take(remaining) + (bias ? last + 2 : 1);
    Interpolate(digits, std::span{cumulative}.first(end + 1));
    // ZBIC consumes one final digit for the interval [0, 1] without changing its counts.
    digits.Take(cumulative[1] + 1);
    for (unsigned i = 0; i <= last; ++i) {
        const auto delta = cumulative[i + 1] - cumulative[i];
        const auto amount = delta < bias ? 1 : delta - bias;
        if (amount > remaining) {
            return kCorrupt;
        }
        counts[i] = delta < bias ? -1 : static_cast<short>(amount);
        remaining -= amount;
    }
    if (remaining || !digits.Finished()) {
        return kCorrupt;
    }
    *maximum = last;
    *log = table_log;
    return length + 1;
}

extern "C" std::size_t LxBic_ZSTD_findFrameCompressedSize(const void*, std::size_t);
extern "C" std::size_t LxBic_ZSTD_decompress(void*, std::size_t, const void*, std::size_t);

bool DecodeZbic(std::span<const u8> stored, std::span<u8> output) {
    return stored.size() >= 4 && stored[0] == 'Z' && stored[1] == 'B' && stored[2] == 'I' &&
           stored[3] == 'C' &&
           LxBic_ZSTD_findFrameCompressedSize(stored.data(), stored.size()) == stored.size() &&
           LxBic_ZSTD_decompress(output.data(), output.size(), stored.data(), stored.size()) == output.size();
}

} // namespace lichii::os::loader
