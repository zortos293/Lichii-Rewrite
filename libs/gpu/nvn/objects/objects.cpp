// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// Ported from nxnative (MIT), Copyright (c) 2026 seedds: dm/gfx/nvn/nvn_obj.h
#include "gpu/nvn/objects/objects.hpp"

#include <limits>

namespace lichii::gpu::nvn {

static_assert(sizeof(PoolBuilder) <= 0x40);
static_assert(sizeof(Pool) <= 0x100);

std::span<std::byte> Memory::Access(GuestRange range, bool writable) const {
    if (!range.address || range.size > std::numeric_limits<u64>::max() - range.address) {
        return {};
    }
    if (mapping) {
        const auto view = mapping->Pin(range, writable);
        return view.size() == range.size ? view : std::span<std::byte>{};
    }
    if (range.address < base || range.size > bytes.size() ||
        range.address - base > bytes.size() - range.size) {
        return {};
    }
    return bytes.subspan(range.address - base, range.size);
}

std::optional<GuestRange> Pool::Slice(i64 offset, u64 size) const {
    const auto storage = description.storage;
    if (offset < 0 || size > storage.size || static_cast<u64>(offset) > storage.size - size) {
        return {};
    }
    return GuestRange{storage.address + static_cast<u64>(offset), size};
}

bool Pools::Initialize(u64 address, const PoolBuilder& builder) {
    const Pool pool{PoolId{next_}, builder};
    if (pools_.contains(address) || memory_.View(builder.storage).empty() || !memory_.Write(address, pool)) {
        return false;
    }
    pools_.emplace(address, pool);
    ++next_;
    return true;
}

const Pool* Pools::Find(u64 address) const {
    const auto it = pools_.find(address);
    if (it == pools_.end() || memory_.Read<PoolId>(address) != it->second.id) {
        return nullptr;
    }
    return &it->second;
}

std::optional<Pool> Pools::Finalize(u64 address) {
    const auto* pool = Find(address);
    if (!pool || !memory_.Write(address, Pool{})) {
        return {};
    }
    const auto retired = *pool;
    pools_.erase(address);
    return retired;
}

} // namespace lichii::gpu::nvn
