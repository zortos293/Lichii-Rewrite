// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
// Layouts: Lichii 9f36998388ae, partition_filesystem.h, card_image.h and fssystem_nca_header.h.
#include "os/fs/container/container.hpp"

#include <set>

#include "os/fs/container/layout.hpp"

namespace lichii::os::fs::container {
using namespace layout;

Parsed<Bytes> Slice(Bytes image, u64 offset, u64 length) {
    if (offset > image.size() || length > image.size() - offset) {
        return std::unexpected(ContainerError::OutOfBounds);
    }
    return image.subspan(offset, length);
}

namespace {

Parsed<std::vector<File>> OpenPartition(Bytes image, bool hashed, u64 header_size = 0) {
    if (image.size() < 16 || !StartsWith(image, hashed ? "HFS0" : "PFS0")) {
        return std::unexpected(ContainerError::InvalidLayout);
    }
    const u64 count = Field<u32>(image, 4);
    const u64 stride = hashed ? 64 : 24;
    const u64 table_size = Field<u32>(image, 8);
    const u64 data_start = 16 + stride * count + table_size;
    if (count > 1'000'000 || data_start > image.size() || (header_size && header_size != data_start)) {
        return std::unexpected(ContainerError::InvalidLayout);
    }
    const auto pool = image.subspan(data_start - table_size, table_size);
    const auto data = image.subspan(data_start);
    std::vector<File> files;
    std::set<std::string_view> names;
    std::vector<std::pair<u64, u64>> extents;
    for (u64 i = 0; i < count; ++i) {
        const auto record = image.subspan(16 + i * stride, stride);
        const u64 start = Field<u64>(record, 0);
        const auto body = Slice(data, start, Field<u64>(record, 8));
        const u32 index = Field<u32>(record, 16);
        if (!body || index >= pool.size()) {
            return std::unexpected(ContainerError::OutOfBounds);
        }
        const auto text = pool.subspan(index, std::min<std::size_t>(256, pool.size() - index));
        const auto end = std::ranges::find(text, 0);
        const std::string_view name(reinterpret_cast<const char*>(text.data()),
                                    static_cast<std::size_t>(end - text.begin()));
        if (end == text.end() || !IsName(name) || !names.insert(name).second) {
            return std::unexpected(ContainerError::InvalidLayout);
        }
        if (!body->empty()) {
            extents.emplace_back(start, start + body->size());
        }
        files.push_back({name, *body});
    }
    std::ranges::sort(extents);
    for (std::size_t i = 1; i < extents.size(); ++i) {
        if (extents[i].first < extents[i - 1].second) {
            return std::unexpected(ContainerError::InvalidLayout);
        }
    }
    if (hashed) {
        for (u64 i = 0; i < count; ++i) {
            const auto record = image.subspan(16 + i * stride, stride);
            const auto region = Slice(files[i].data, Field<u64>(record, 24), Field<u32>(record, 20));
            if (!region || region->empty() || !MatchesDigest(*region, record.subspan(32, 32))) {
                return std::unexpected(ContainerError::Integrity);
            }
        }
    }
    return files;
}

} // namespace

Parsed<std::vector<File>> OpenNsp(Bytes image) {
    return OpenPartition(image, false);
}

Parsed<GameCard> OpenXci(Bytes image) {
    if (image.size() < 0x200 || !StartsWith(image.subspan(0x100), "HEAD")) {
        return std::unexpected(ContainerError::InvalidLayout);
    }
    if (!IsZero(image.first(0x100)) || !IsZero(image.subspan(0x120, 16)) ||
        !IsZero(image.subspan(0x180, 12))) {
        return std::unexpected(ContainerError::ProtectedOrOpaque);
    }
    const u64 offset = Field<u64>(image, 0x130);
    const u64 size = Field<u64>(image, 0x138);
    const auto header = Slice(image, offset, size);
    if (!header || offset < 0x200 || size < 16) {
        return std::unexpected(ContainerError::InvalidLayout);
    }
    if (!MatchesDigest(*header, image.subspan(0x140, 32))) {
        return std::unexpected(ContainerError::Integrity);
    }
    auto root = OpenPartition(image.subspan(offset), true, size);
    if (!root) {
        return std::unexpected(root.error());
    }
    GameCard card{Field<u64>(image, 0x110), {}};
    for (const auto& partition : *root) {
        auto files = OpenPartition(partition.data, true);
        if (!files) {
            return std::unexpected(files.error());
        }
        card.partitions.push_back({partition, std::move(*files)});
    }
    return card;
}

Parsed<std::vector<SectionLayout>> layout::ReadSections(Bytes image, u64 size) {
    if (image.size() < 0xc00) {
        return std::unexpected(ContainerError::OutOfBounds);
    }
    if (!StartsWith(image.subspan(0x200), "NCA3") || !IsZero(image.first(0x200)) ||
        !IsZero(image.subspan(0x206, 2)) || image[0x220] != 0 || !IsZero(image.subspan(0x230, 16)) ||
        !IsZero(image.subspan(0x300, 0x100))) {
        return std::unexpected(ContainerError::ProtectedOrOpaque);
    }
    if (Field<u64>(image, 0x208) != size || image[0x204] > 1 || image[0x205] > 5) {
        return std::unexpected(ContainerError::InvalidLayout);
    }
    std::vector<SectionLayout> sections;
    u64 previous_end = 0xc00;
    for (u32 slot = 0; slot < 4; ++slot) {
        const auto record = image.subspan(0x240 + slot * 16, 16);
        if (IsZero(record)) {
            continue;
        }
        const u64 start = u64{Field<u32>(record, 0)} * 512;
        const u64 end = u64{Field<u32>(record, 4)} * 512;
        if (start < previous_end || end <= start || end > size) {
            return std::unexpected(ContainerError::InvalidLayout);
        }
        const auto fs = image.subspan(0x400 + slot * 512, 512);
        if (fs[4] != 1) {
            return std::unexpected(ContainerError::ProtectedOrOpaque);
        }
        if (Field<u16>(fs, 0) != 2 || fs[2] > 1 || fs[3] != 1 || fs[5] != 0 || !IsZero(fs.subspan(0x100))) {
            return std::unexpected(ContainerError::Unsupported);
        }
        const auto digest = image.subspan(0x280 + slot * 32, 32);
        if (!MatchesDigest(fs, digest)) {
            return std::unexpected(ContainerError::Integrity);
        }
        sections.push_back({slot, static_cast<FileSystem>(fs[2]), start, end});
        previous_end = end;
    }
    if (sections.empty()) {
        return std::unexpected(ContainerError::InvalidLayout);
    }
    return sections;
}

Parsed<Archive> OpenNca(Bytes image) {
    auto sections = ReadSections(image, image.size());
    if (!sections) {
        return std::unexpected(sections.error());
    }
    Archive archive{Field<u64>(image, 0x210), static_cast<Content>(image[0x205]), {}};
    for (auto [slot, type, start, end] : *sections) {
        archive.sections.push_back({slot, type, image.subspan(start, end - start)});
    }
    return archive;
}

} // namespace lichii::os::fs::container
