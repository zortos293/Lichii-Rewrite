// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// Ported from nxnative (MIT), Copyright (c) 2026 seedds: dm/gfx/nvn/hle_nvn.c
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
    if (!pin || !pin->value || size > std::numeric_limits<u64>::max() - pin->value ||
        (pool.Virtual() ? pin->value % Pool::kPage != 0 : !pin->owner)) {
        return false;
    }
    const auto next = pools_.lower_bound(pin->value);
    if (next != pools_.end() && pin->value + size > next->first) {
        return false;
    }
    if (next != pools_.begin()) {
        const auto& [base, previous] = *std::prev(next);
        if (pin->value - base < previous.pool.description.storage.size) {
            return false;
        }
    }
    pools_.emplace_hint(next, pin->value, Mapping{pool, std::move(pin->owner), {}});
    return true;
}

void MappedResources::Close(PoolId id) {
    const auto base = Address(id);
    if (!base) {
        return;
    }
    if (pools_.at(*base).pool.Physical()) {
        for (auto& [_, mapping] : pools_) {
            std::erase_if(mapping.aliases, [id](const auto& item) { return item.second.physical == id; });
        }
    }
    pools_.erase(*base);
}

std::optional<u64> MappedResources::Address(PoolId id) const {
    for (const auto& [base, mapping] : pools_) {
        if (mapping.pool.id == id) {
            return base;
        }
    }
    return {};
}

bool MappedResources::MapVirtual(PoolId id, u64 offset, u64 size, const Pool* physical, u64 source) {
    const auto base = Address(id);
    if (!base || !size || size % Pool::kPage || offset % Pool::kPage) {
        return false;
    }
    auto& mapping = pools_.at(*base);
    const auto length = mapping.pool.description.storage.size;
    if (!mapping.pool.Virtual() || size > length || offset > length - size) {
        return false;
    }
    if (physical &&
        (!physical->Physical() || physical->description.device != mapping.pool.description.device ||
         source % Pool::kPage || size > physical->description.storage.size ||
         source > physical->description.storage.size - size || !Address(physical->id))) {
        return false;
    }
    auto& aliases = mapping.aliases;
    const auto split = [&](u64 at) {
        auto next = aliases.lower_bound(at);
        if (next != aliases.begin()) {
            auto& [start, alias] = *std::prev(next);
            if (at < alias.end) {
                next = aliases.emplace_hint(next, at,
                                            Alias{alias.end, alias.source + (at - start), alias.physical});
                alias.end = at;
            }
        }
        return next;
    };
    const auto first = split(offset);
    const auto last = split(offset + size);
    aliases.erase(first, last);
    if (physical) {
        aliases.emplace_hint(last, offset, Alias{offset + size, source, physical->id});
    }
    return true;
}

MappedResources::Table::const_iterator MappedResources::Find(u64 address, u64 size) const {
    const auto end = pools_.upper_bound(address);
    if (end == pools_.begin() || !size) {
        return pools_.end();
    }
    const auto& [base, mapping] = *std::prev(end);
    const auto length = mapping.pool.description.storage.size;
    if (size > length || address - base > length - size ||
        (mapping.pool.description.flags & Pool::kGpuNoAccess)) {
        return pools_.end();
    }
    return std::prev(end);
}

std::optional<Pinned<BufferRange>> MappedResources::Pin(const Mapping& mapping, u64 offset, u64 size) {
    const auto range = mappings_.Resolve(mapping.pool.id, offset, size);
    if (!range || range->pool != mapping.pool.id || range->offset != offset || range->size != size) {
        return {};
    }
    return Pinned<BufferRange>{*range, mapping.owner};
}

std::optional<Pinned<ShaderRange>> MappedResources::Shader(u64 address, u64 size) {
    const auto it = Find(address, size);
    if (it == pools_.end() || it->second.pool.Virtual() ||
        !(it->second.pool.description.flags & Pool::kShaderCode)) {
        return {};
    }
    auto pin = Pin(it->second, address - it->first, size);
    if (!pin) {
        return {};
    }
    return Pinned<ShaderRange>{{it->second.pool, pin->value}, std::move(pin->owner)};
}

bool MappedResources::Register(PoolId pool, u64 offset, DescriptorWords words, DescriptorValue value,
                               u64 reserved_for) {
    const auto base = Address(pool);
    const bool sampler = std::holds_alternative<SamplerDescription>(value);
    if (!base || (sampler && !next_sampler_)) {
        return false;
    }
    auto& mapping = pools_.at(*base);
    const auto slice = mapping.pool.Slice(static_cast<i64>(offset), sizeof(words));
    if (!slice || !memory_.Write(slice->address, words)) {
        return false;
    }
    mapping.descriptors.insert_or_assign(
        offset, Registration{words, value, SamplerId{sampler ? next_sampler_++ : 0}, reserved_for});
    return true;
}

std::optional<Pinned<const MappedResources::Registration*>>
MappedResources::Slot(const DescriptorRange& range, u32 id) {
    const auto base = Address(range.pool);
    if (!base || id >= range.count) {
        return {};
    }
    const auto& mapping = pools_.at(*base);
    const u64 offset = range.offset + id * sizeof(DescriptorWords);
    const auto it = mapping.descriptors.find(offset);
    if (it == mapping.descriptors.end() ||
        memory_.Read<DescriptorWords>(mapping.pool.description.storage.address + offset) !=
            it->second.words) {
        return {};
    }
    auto pin = Pin(mapping, offset, sizeof(DescriptorWords));
    if (!pin) {
        return {};
    }
    return Pinned<const Registration*>{&it->second, std::move(pin->owner)};
}

std::optional<NullSampledImage> MappedResources::UnboundTexture(const DescriptorPools& pools) {
    if (!pools.textures || !pools.samplers || !pools.textures->count) {
        return {};
    }
    const auto base = Address(pools.textures->pool);
    if (!base) {
        return {};
    }
    const auto& mapping = pools_.at(*base);
    const auto offset = pools.textures->offset;
    if (mapping.descriptors.contains(offset) || !Pin(mapping, offset, sizeof(DescriptorWords)) ||
        memory_.Read<DescriptorWords>(mapping.pool.description.storage.address + offset) !=
            DescriptorWords{}) {
        return {};
    }
    const auto sampler = Slot(*pools.samplers, 0);
    if (!sampler || !sampler->value->reserved_for || sampler->value->reserved_for != pools.samplers->serial) {
        return {};
    }
    const auto* description = std::get_if<SamplerDescription>(&sampler->value->resource);
    if (!description) {
        return {};
    }
    return NullSampledImage{*description};
}

std::optional<Pinned<SampledImage>> MappedResources::Texture(u64 handle, const DescriptorPools& pools) {
    if (!ValidTextureHandle(handle) || !pools.textures || !pools.samplers) {
        return {};
    }
    const auto texture = Slot(*pools.textures, static_cast<u32>(handle & 0xfffff));
    const auto sampler = Slot(*pools.samplers, static_cast<u32>(handle >> 20));
    if (!texture || !sampler) {
        return {};
    }
    const auto* image = std::get_if<ImageView>(&texture->value->resource);
    const auto* description = std::get_if<SamplerDescription>(&sampler->value->resource);
    if (!image || !description) {
        return {};
    }
    const auto& storage = image->storage;
    const auto base = Address(storage.pool);
    if (!base) {
        return {};
    }
    auto pin = Pin(pools_.at(*base), storage.offset, storage.size);
    if (!pin) {
        return {};
    }
    SampledImage sampled{*image, sampler->value->sampler, *description};
    sampled.image.storage = pin->value;
    auto owners = std::array{texture->owner, sampler->owner, std::move(pin->owner)};
    return Pinned<SampledImage>{sampled, std::make_shared<decltype(owners)>(std::move(owners))};
}

bool MappedResources::IsVirtual(u64 address, u64 size) const {
    const auto it = Find(address, size);
    return it != pools_.end() && it->second.pool.Virtual();
}

std::optional<Pinned<BufferRange>> MappedResources::Buffer(u64 address, u64 size) {
    return Resident(address, size);
}

std::optional<Pinned<BufferRange>> MappedResources::IndexRange(u64 address) {
    return Resident(address, {});
}

std::optional<Pinned<BufferRange>> MappedResources::Resident(u64 address, std::optional<u64> size) {
    const auto it = Find(address, size.value_or(1));
    if (it == pools_.end()) {
        return {};
    }
    const auto& [base, mapping] = *it;
    const auto offset = address - base;
    if (!mapping.pool.Virtual()) {
        return Pin(mapping, offset, size.value_or(mapping.pool.description.storage.size - offset));
    }
    const auto& aliases = mapping.aliases;
    auto segment = aliases.upper_bound(offset);
    if (segment == aliases.begin() || offset >= std::prev(segment)->second.end) {
        return {};
    }
    --segment;
    const auto id = segment->second.physical;
    const auto source = segment->second.source + (offset - segment->first);
    auto end = segment->second.end;
    while (!size || end - offset < *size) {
        ++segment;
        if (segment == aliases.end() || segment->first != end || segment->second.physical != id ||
            segment->second.source != source + (end - offset)) {
            if (size) {
                return {};
            }
            break;
        }
        end = segment->second.end;
    }
    const auto physical = Address(id);
    if (!physical) {
        return {};
    }
    return Pin(pools_.at(*physical), source, size.value_or(end - offset));
}

std::optional<ReportTarget> MappedResources::ReportAddress(BufferRange range) const {
    const auto base = Address(range.pool);
    if (!base) {
        return {};
    }
    const auto slice = pools_.at(*base).pool.Slice(static_cast<i64>(range.offset), range.size);
    if (!slice) {
        return {};
    }
    return ReportTarget{memory_, slice->address};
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
