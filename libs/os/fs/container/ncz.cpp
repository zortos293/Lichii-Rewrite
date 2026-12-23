// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
// NCZSECTN and NCZBLOCK layouts: Lichii 9f36998388ae, ncz_decompressor.cpp.
#include "os/fs/container/container.hpp"

#include "os/fs/container/layout.hpp"

namespace lichii::os::fs::container {
using namespace layout;
namespace {
constexpr u64 kPrefix = 0x4000;
constexpr u64 kTable = kPrefix + 16;

Parsed<void> DecodeBlocks(Bytes stream, std::span<u8> out) {
    if (stream.size() < 24 || stream[8] != 2 || stream[9] != 1 || stream[10] != 0 || stream[11] < 14 ||
        stream[11] > 32) {
        return std::unexpected(ContainerError::Unsupported);
    }
    const u64 block = u64{1} << stream[11];
    const u64 count = Field<u32>(stream, 12);
    if (Field<u64>(stream, 16) != out.size() || count != 1 + (out.size() - 1) / block ||
        count * 4 > stream.size() - 24) {
        return std::unexpected(ContainerError::InvalidLayout);
    }
    auto data = stream.subspan(24 + count * 4);
    for (u64 i = 0; i < count; ++i) {
        const u32 stored = Field<u32>(stream, 24 + i * 4);
        const auto dest = out.first(std::min<u64>(out.size(), block));
        if (stored == 0 || stored > data.size() || stored > dest.size()) {
            return std::unexpected(ContainerError::InvalidLayout);
        }
        if (stored == dest.size()) {
            std::ranges::copy(data.first(stored), dest.begin());
        } else if (!DecodeFrame(data.first(stored), dest)) {
            return std::unexpected(ContainerError::Compression);
        }
        data = data.subspan(stored);
        out = out.subspan(dest.size());
    }
    if (!data.empty()) {
        return std::unexpected(ContainerError::InvalidLayout);
    }
    return {};
}

} // namespace

Parsed<u64> NczSize(Bytes image) {
    if (image.size() < kTable || !StartsWith(image.subspan(kPrefix), "NCZSECTN")) {
        return std::unexpected(ContainerError::InvalidLayout);
    }
    const u64 size = Field<u64>(image, 0x208);
    auto sections = ReadSections(image, size);
    if (!sections) {
        return std::unexpected(sections.error());
    }
    const u64 count = Field<u64>(image, kPrefix + 8);
    if (count == 0 || count > 65536 || kTable + count * 64 >= image.size() || size <= kPrefix ||
        size != sections->back().end) {
        return std::unexpected(ContainerError::InvalidLayout);
    }
    u64 next = kPrefix;
    for (u64 i = 0; i < count; ++i) {
        const auto record = image.subspan(kTable + i * 64, 64);
        if (Field<u64>(record, 16) != 1 || !IsZero(record.subspan(24))) {
            return std::unexpected(ContainerError::ProtectedOrOpaque);
        }
        const u64 length = Field<u64>(record, 8);
        if (Field<u64>(record, 0) != next || !length || length > size - next) {
            return std::unexpected(ContainerError::InvalidLayout);
        }
        next += length;
    }
    if (next != size) {
        return std::unexpected(ContainerError::InvalidLayout);
    }
    return size;
}

Parsed<Archive> DecodeNcz(Bytes image, std::span<u8> output) {
    auto size = NczSize(image);
    if (!size) {
        return std::unexpected(size.error());
    }
    if (*size != output.size() || Overlap(image, output)) {
        return std::unexpected(ContainerError::OutOfBounds);
    }
    const auto stream = image.subspan(kTable + Field<u64>(image, kPrefix + 8) * 64);
    auto body = output.subspan(kPrefix);
    if (StartsWith(stream, "NCZBLOCK")) {
        auto result = DecodeBlocks(stream, body);
        if (!result) {
            return std::unexpected(result.error());
        }
    } else if (!DecodeFrame(stream, body)) {
        return std::unexpected(ContainerError::Compression);
    }
    std::ranges::copy(image.first(kPrefix), output.begin());
    return OpenNca(output);
}

} // namespace lichii::os::fs::container
