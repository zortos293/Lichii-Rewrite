#include "gpu/nvn/guest/resources.hpp"

#include <algorithm>
#include <limits>

namespace lichii::gpu::nvn {

bool MappedResources::Open(const Pool& pool) {
    const auto size = pool.description.storage.size;
    if (!size || Address(pool.id)) {
        return false;
    }
    auto pin = mappings_.MapPool(pool);
    if (!pin || !pin->value || !pin->owner || size > std::numeric_limits<u64>::max() - pin->value) {
        return false;
    }
    const auto next = pools_.lower_bound(pin->value);
    if (next != pools_.end() && pin->value + size > next->first) {
        return false;
    }
    if (next != pools_.begin()) {
        const auto& [base, previous] = *std::prev(next);
        if (pin->value - base < previous.size) {
            return false;
        }
    }
    pools_.emplace_hint(next, pin->value, Mapping{pool.id, size, std::move(pin->owner)});
    return true;
}

void MappedResources::Close(PoolId id) {
    std::erase_if(pools_, [id](const auto& item) { return item.second.id == id; });
}

std::optional<u64> MappedResources::Address(PoolId id) const {
    for (const auto& [base, mapping] : pools_) {
        if (mapping.id == id) {
            return base;
        }
    }
    return {};
}

std::optional<Pinned<BufferRange>> MappedResources::Buffer(u64 address, u64 size) {
    const auto end = pools_.upper_bound(address);
    if (end == pools_.begin() || !size) {
        return {};
    }
    const auto& [base, mapping] = *std::prev(end);
    const auto offset = address - base;
    if (size > mapping.size || offset > mapping.size - size) {
        return {};
    }
    const auto range = mappings_.Resolve(mapping.id, offset, size);
    if (!range) {
        return {};
    }
    return Pinned<BufferRange>{*range, mapping.owner};
}

std::optional<Pinned<BufferRange>> MappedResources::Upload(std::span<const std::byte> bytes) {
    auto space = mappings_.ReserveUpload(bytes.size());
    if (!space || !space->owner || space->value.bytes.size() != bytes.size()) {
        return {};
    }
    const auto& [pool, offset, destination] = space->value;
    const auto range = mappings_.Resolve(pool, offset, bytes.size());
    if (!range) {
        return {};
    }
    std::ranges::copy(bytes, destination.begin());
    return Pinned<BufferRange>{*range, std::move(space->owner)};
}

u64 MappedResources::Generation(BufferRange range) {
    const auto current = mappings_.Resolve(range.pool, range.offset, range.size);
    if (!current) {
        failed_ = true;
        throw MissingGeneration{};
    }
    return current->generation;
}

} // namespace lichii::gpu::nvn
