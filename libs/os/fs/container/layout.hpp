#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <functional>

#include <picosha2.h>
#include <zstd.h>

#include "os/fs/container/container.hpp"

namespace lichii::os::fs::container::layout {

struct SectionLayout {
    u32 slot;
    FileSystem type;
    u64 start;
    u64 end;
};

Parsed<std::vector<SectionLayout>> ReadSections(Bytes image, u64 size);

inline bool Overlap(Bytes a, Bytes b) {
    std::less<const u8*> before;
    return !a.empty() && !b.empty() && before(a.data(), b.data() + b.size()) &&
           before(b.data(), a.data() + a.size());
}

template <class T>
T Field(Bytes record, std::size_t offset) {
    static_assert(std::endian::native == std::endian::little);
    T value;
    std::memcpy(&value, record.data() + offset, sizeof(value));
    return value;
}

inline bool StartsWith(Bytes data, std::string_view magic) {
    return data.size() >= magic.size() && std::memcmp(data.data(), magic.data(), magic.size()) == 0;
}

inline bool IsZero(Bytes data) {
    return std::ranges::all_of(data, [](u8 byte) { return byte == 0; });
}

inline bool IsName(std::string_view name) {
    return !name.empty() && name != "." && name != ".." && name.find_first_of("/\\:\0", 0, 4) == name.npos;
}

inline bool MatchesDigest(Bytes bytes, Bytes digest) {
    picosha2::hash256_one_by_one hasher;
    while (!bytes.empty()) {
        const auto chunk = bytes.first(std::min<std::size_t>(bytes.size(), 65536));
        hasher.process(chunk.begin(), chunk.end());
        bytes = bytes.subspan(chunk.size());
    }
    hasher.finish();
    std::array<u8, 32> actual{};
    hasher.get_hash_bytes(actual.begin(), actual.end());
    return std::ranges::equal(actual, digest);
}

inline bool DecodeFrame(Bytes stored, std::span<u8> out) {
    const auto size = ZSTD_findFrameCompressedSize(stored.data(), stored.size());
    if (ZSTD_isError(size) || size != stored.size()) {
        return false;
    }
    const auto written = ZSTD_decompress(out.data(), out.size(), stored.data(), stored.size());
    return !ZSTD_isError(written) && written == out.size();
}

} // namespace lichii::os::fs::container::layout
