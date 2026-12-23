// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
// BKTR: Lichii 9f36998388ae, fssystem_bucket_tree.h and fssystem_indirect_storage.h.
#include "os/fs/container/bktr.hpp"

#include <limits>

#include "os/fs/container/layout.hpp"

namespace lichii::os::fs::container {
using namespace layout;

Parsed<IndirectStorage> OpenBktr(Bytes header, Bytes table, Bytes base, Bytes patch) {
    constexpr u64 kNode = 16 * 1024;
    constexpr u64 kEntries = (kNode - 16) / 20;
    constexpr u64 kRootSlots = (kNode - 16) / 8;
    if (header.size() != 16 || !StartsWith(header, "BKTR") || Field<u32>(header, 4) != 1) {
        return std::unexpected(ContainerError::InvalidLayout);
    }
    const u64 count = Field<u32>(header, 8);
    const u64 leaves = (count + kEntries - 1) / kEntries;
    if (leaves > kRootSlots) {
        return std::unexpected(ContainerError::Unsupported);
    }
    if (!count || table.size() != (leaves + 1) * kNode || Field<u32>(table, 0) != 0 ||
        Field<u32>(table, 4) != leaves) {
        return std::unexpected(ContainerError::InvalidLayout);
    }
    IndirectStorage storage;
    storage.base_ = base;
    storage.patch_ = patch;
    const u64 size = Field<u64>(table, 8);
    if (size > std::numeric_limits<i64>::max()) {
        return std::unexpected(ContainerError::InvalidLayout);
    }
    u64 next = 0;
    for (u64 i = 0; i < leaves; ++i) {
        const auto leaf = table.subspan((i + 1) * kNode, kNode);
        const u64 entries = std::min(count - i * kEntries, kEntries);
        const u64 limit = Field<u64>(leaf, 8);
        if (Field<u64>(table, 16 + i * 8) != next || Field<u32>(leaf, 0) != i ||
            Field<u32>(leaf, 4) != entries || limit > size) {
            return std::unexpected(ContainerError::InvalidLayout);
        }
        for (u64 j = 0; j < entries; ++j) {
            const u64 at = 16 + j * 20;
            const u64 end = j + 1 == entries ? limit : Field<u64>(leaf, at + 20);
            const auto source = Field<u32>(leaf, at + 16);
            if (Field<u64>(leaf, at) != next || end <= next || end > limit || source > 1) {
                return std::unexpected(ContainerError::InvalidLayout);
            }
            auto data = Slice(source == 0 ? base : patch, Field<u64>(leaf, at + 8), end - next);
            if (!data) {
                return std::unexpected(data.error());
            }
            storage.extents_.push_back({next, *data});
            next = end;
        }
    }
    if (next != size) {
        return std::unexpected(ContainerError::InvalidLayout);
    }
    return storage;
}

Parsed<void> IndirectStorage::Read(u64 offset, std::span<u8> output) const {
    if (offset > Size() || output.size() > Size() - offset || Overlap(base_, output) ||
        Overlap(patch_, output)) {
        return std::unexpected(ContainerError::OutOfBounds);
    }
    if (output.empty()) {
        return {};
    }
    auto it = std::ranges::upper_bound(extents_, offset, {}, &Extent::start) - 1;
    while (!output.empty()) {
        const auto source = it->data.subspan(offset - it->start);
        const auto part = source.first(std::min(source.size(), output.size()));
        std::ranges::copy(part, output.begin());
        output = output.subspan(part.size());
        offset += part.size();
        ++it;
    }
    return {};
}

} // namespace lichii::os::fs::container
