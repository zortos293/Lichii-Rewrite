// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
// NUP v1 records: Lichii 9f36998388ae, nup_writer.cpp and nup_container.cpp.
#include "os/fs/container/nup.hpp"

#include <set>

#include "os/fs/container/layout.hpp"

namespace lichii::os::fs::container {
using namespace layout;

Parsed<void> Member::Extract(std::span<u8> output) const {
    if (output.size() != size || Overlap(stored, output) || Overlap(digest, output)) {
        return std::unexpected(ContainerError::OutOfBounds);
    }
    if (codec == Codec::Raw && stored.size() == size) {
        std::ranges::copy(stored, output.begin());
    } else if (codec != Codec::Zstandard || !DecodeFrame(stored, output)) {
        return std::unexpected(ContainerError::Compression);
    }
    if (!MatchesDigest(output, digest)) {
        return std::unexpected(ContainerError::Integrity);
    }
    return {};
}

namespace {

constexpr u64 kMaxTable = 64 * 1024 * 1024;
constexpr u64 kMaxNodes = 1'000'000;
constexpr u64 kMaxDecodedMember = 256 * 1024 * 1024;

std::optional<u32> DirectoryIndex(u32 index) {
    return index == ~u32{0} ? std::nullopt : std::optional{index};
}

Parsed<std::string_view> Name(Bytes pool, Bytes record) {
    const auto text = Slice(pool, Field<u32>(record, 0), Field<u32>(record, 4));
    if (!text || text->size() > 255) {
        return std::unexpected(ContainerError::InvalidLayout);
    }
    return std::string_view(reinterpret_cast<const char*>(text->data()), text->size());
}

bool ReadMetadata(Package& package, Bytes data, std::size_t& remaining) {
    while (!data.empty()) {
        if (data.size() < 8 || remaining == 0 || Field<u16>(data, 2) != 0) {
            return false;
        }
        const auto value = Slice(data, 8, Field<u32>(data, 4));
        if (!value) {
            return false;
        }
        package.metadata.push_back({static_cast<MetadataTag>(Field<u16>(data, 0)), *value});
        --remaining;
        data = data.subspan(8 + value->size());
    }
    return true;
}

bool LinkTree(Nup& nup, Bytes records, Bytes children) {
    const auto dirs = nup.directories.size();
    std::vector<bool> seen(dirs + nup.files.size());
    std::vector<bool> used(children.size() / 4);
    std::vector<u32> queue;
    for (const auto& package : nup.packages) {
        if (package.root >= dirs || seen[package.root] || (package.exefs && package.exefs == package.romfs)) {
            return false;
        }
        queue.push_back(package.root);
        seen[package.root] = true;
    }
    for (std::size_t i = 0; i < queue.size(); ++i) {
        const u32 id = queue[i];
        auto& dir = nup.directories[id];
        const auto record = records.subspan(id * 24, 24);
        const u64 first = Field<u32>(record, 8);
        const u64 end = first + Field<u32>(record, 12);
        if (end > used.size()) {
            return false;
        }
        std::set<std::string_view> names;
        for (u64 slot = first; slot < end; ++slot) {
            const u32 child = Field<u32>(children, slot * 4);
            if (used[slot] || child >= seen.size() || seen[child]) {
                return false;
            }
            used[slot] = seen[child] = true;
            const auto name = child < dirs ? nup.directories[child].name : nup.files[child - dirs].name;
            if (!IsName(name) || !names.insert(name).second) {
                return false;
            }
            if (child < dirs) {
                queue.push_back(child);
                dir.directories.push_back(child);
            } else {
                dir.files.push_back(static_cast<u32>(child - dirs));
            }
        }
    }
    for (const auto& package : nup.packages) {
        const auto& direct = nup.directories[package.root].directories;
        for (auto index : {package.exefs, package.romfs}) {
            if (index && !std::ranges::contains(direct, *index)) {
                return false;
            }
        }
    }
    return std::ranges::find(seen, false) == seen.end() && std::ranges::find(used, false) == used.end();
}

} // namespace

Parsed<Nup> OpenNup(Bytes image) {
    if (image.size() < 128 || !StartsWith(image, "NUP\1") || Field<u16>(image, 4) != 128 ||
        Field<u16>(image, 6) != 1 || Field<u32>(image, 76) != 0 || Field<u64>(image, 64) != image.size()) {
        return std::unexpected(ContainerError::InvalidLayout);
    }
    const u64 offset = Field<u64>(image, 8);
    const u64 size = Field<u64>(image, 16);
    const u64 blob = Field<u64>(image, 56);
    if (offset < 128 || size < 48 || size > kMaxTable || blob % 16 || blob > image.size() || offset > blob ||
        size > blob - offset) {
        return std::unexpected(ContainerError::OutOfBounds);
    }
    const auto toc = image.subspan(offset, size);
    if (!MatchesDigest(toc, image.subspan(24, 32))) {
        return std::unexpected(ContainerError::Integrity);
    }
    const u64 packages = Field<u32>(toc, 4);
    const u64 dirs = Field<u64>(toc, 8);
    const u64 files = Field<u64>(toc, 16);
    if (!StartsWith(toc, "TOC\1") || packages == 0 || packages != Field<u32>(image, 72) || packages > dirs ||
        dirs > kMaxNodes || files > kMaxNodes || dirs + files > kMaxNodes) {
        return std::unexpected(ContainerError::InvalidLayout);
    }
    const u64 dir_start = 48 + packages * 64;
    const u64 file_start = dir_start + dirs * 24;
    const u64 child_start = file_start + files * 80;
    const u64 pool_start = Field<u64>(toc, 24);
    const auto pool = Slice(toc, pool_start, Field<u64>(toc, 32));
    if (!pool || pool_start != child_start + (dirs + files - packages) * 4) {
        return std::unexpected(ContainerError::InvalidLayout);
    }

    Nup nup;
    std::size_t remaining_tags = 65536;
    struct Extent {
        u64 start;
        u64 end;
        bool metadata;
    };
    std::vector<Extent> extents;
    for (u64 i = 0; i < packages; ++i) {
        const auto record = toc.subspan(48 + i * 64, 64);
        if (record[24] > 2 || record[25] > 1) {
            return std::unexpected(ContainerError::Unsupported);
        }
        Package package{Field<u64>(record, 0),
                        Field<u32>(record, 20),
                        static_cast<PackageKind>(record[24]),
                        record[25] != 0,
                        Field<u32>(record, 8),
                        DirectoryIndex(Field<u32>(record, 12)),
                        DirectoryIndex(Field<u32>(record, 16)),
                        {}};
        const auto start = Field<u64>(record, 32);
        const auto meta = Slice(image, start, Field<u32>(record, 40));
        if (!meta || (meta->empty() ? start != 0 : start < blob) ||
            !ReadMetadata(package, *meta, remaining_tags)) {
            return std::unexpected(ContainerError::InvalidLayout);
        }
        if (!meta->empty()) {
            extents.push_back({start, start + meta->size(), true});
        }
        nup.packages.push_back(std::move(package));
    }
    for (u64 i = 0; i < dirs; ++i) {
        const auto name = Name(*pool, toc.subspan(dir_start + i * 24, 24));
        if (!name || (!name->empty() && !IsName(*name))) {
            return std::unexpected(ContainerError::InvalidLayout);
        }
        nup.directories.push_back({*name, {}, {}});
    }
    for (u64 i = 0; i < files; ++i) {
        const auto record = toc.subspan(file_start + i * 80, 80);
        const auto name = Name(*pool, record);
        const auto length = Field<u64>(record, 8);
        const auto start = Field<u64>(record, 16);
        const auto stored = Slice(image, start, Field<u64>(record, 24));
        if (record[64] > 1 || record[65] != 0 || (record[64] == 1 && length > kMaxDecodedMember)) {
            return std::unexpected(ContainerError::Unsupported);
        }
        const auto codec = static_cast<Codec>(record[64]);
        if (!name || !stored || (codec == Codec::Raw && stored->size() != length) ||
            (length == 0 ? start != 0 || codec != Codec::Raw
                         : stored->empty() || start < blob || start % 16)) {
            return std::unexpected(ContainerError::InvalidLayout);
        }
        if (!stored->empty()) {
            extents.push_back({start, start + stored->size(), false});
        }
        nup.files.push_back({*name, length, codec, *stored, record.subspan(32, 32)});
    }
    std::ranges::sort(extents, {}, &Extent::start);
    for (std::size_t i = 1; i < extents.size(); ++i) {
        const auto& curr = extents[i];
        const auto& prev = extents[i - 1];
        if (curr.start < prev.end &&
            (curr.metadata || prev.metadata || curr.start != prev.start || curr.end != prev.end)) {
            return std::unexpected(ContainerError::InvalidLayout);
        }
    }
    if (!LinkTree(nup, toc.subspan(dir_start, dirs * 24),
                  toc.subspan(child_start, pool_start - child_start))) {
        return std::unexpected(ContainerError::InvalidLayout);
    }
    return nup;
}

} // namespace lichii::os::fs::container
