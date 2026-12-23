// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors

#include "gpu/shader/snx/cache.hpp"

#include "gpu/shader/snx/revision.hpp"

#include <algorithm>
#include <limits>
#include <utility>

namespace lichii::gpu::shader {
namespace {

u64 SourceHash(GuestIsa isa, Stage stage, std::span<const std::byte> code, std::span<const u32> header) {
    u64 hash = 14695981039346656037ull;
    auto append = [&](std::span<const std::byte> bytes) {
        for (auto byte : bytes) {
            hash = (hash ^ std::to_integer<u8>(byte)) * 1099511628211ull;
        }
    };
    append(std::as_bytes(std::span(kTranslatorRevision)));
    const std::array prefix{std::byte(isa), std::byte(stage), std::byte(header.size())};
    append(prefix);
    append(std::as_bytes(header));
    append(code);
    return hash;
}

} // namespace

CachedShader::CachedShader(Translated translated) : module(std::move(translated)) {
    for (std::size_t i = 0; i < module.resources.size(); ++i) {
        const auto& resource = module.resources[i];
        if (std::holds_alternative<Texture>(resource.source)) {
            samplers.emplace(SamplerKey{resource.set, resource.binding}, i);
        }
    }
}

std::optional<u32> CachedShader::ReadHandle(SamplerKey key, u32 element, u32 texture_bank,
                                            const ConstantReader& read) const {
    const auto it = samplers.find(key);
    if (it == samplers.end() || !read) {
        return {};
    }
    const auto& texture = std::get<Texture>(module.resources[it->second].source);
    const u64 offset = texture.handle.byte_offset + u64{element} * texture.stride;
    if (element >= texture.count || offset > std::numeric_limits<u32>::max()) {
        return {};
    }
    const auto word = read(texture.bindless ? texture.handle.bank : texture_bank, static_cast<u32>(offset));
    if (!word) {
        return {};
    }
    if (const auto* address = std::get_if<ConstantLocation>(&texture.sampler)) {
        const auto sampler = read(address->bank, address->byte_offset);
        if (!sampler) {
            return {};
        }
        return *word | *sampler;
    }
    if (const auto* immediate = std::get_if<u32>(&texture.sampler)) {
        return *word | *immediate;
    }
    return word;
}

ShaderKey ShaderCache::Intern(GuestIsa isa, Stage stage, std::span<const std::byte> code,
                              std::span<const u32> header) {
    for (auto hash = SourceHash(isa, stage, code, header);; ++hash) {
        const ShaderKey key{hash};
        const auto it = sources.find(key);
        if (it == sources.end()) {
            sources.emplace(
                key, Source{isa, stage, {code.begin(), code.end()}, {header.begin(), header.end()}, {}});
            return key;
        }
        auto& source = it->second;
        if (source.isa == isa && source.stage == stage && std::ranges::equal(source.header, header) &&
            std::ranges::equal(source.code, code)) {
            source.installed = true;
            return key;
        }
    }
}

ShaderCache::Result ShaderCache::Discover(ShaderKey key, PipelineFacts facts, HostCaps caps,
                                          const ConstantReader& read) {
    facts.storage_formats.fill(StorageFormat::Unknown);
    caps.storage_read_without_format = caps.storage_write_without_format = true;
    return Specialize(key, facts, caps, read);
}

ShaderCache::Result ShaderCache::Specialize(ShaderKey key, const PipelineFacts& facts, const HostCaps& caps,
                                            const ConstantReader& read) {
    const auto it = sources.find(key);
    if (it == sources.end() || !it->second.installed) {
        return std::unexpected(Refusal{"program", 0, "unknown shader key"});
    }
    auto& source = it->second;
    Constants snapshot;
    auto sample = [&](u32 bank, u32 offset) {
        const auto [word, inserted] = snapshot.try_emplace({bank, offset});
        if (inserted) {
            word->second = read(bank, offset);
        }
        return word->second;
    };
    for (auto& variant : source.variants) {
        if (variant.facts != facts || variant.caps != caps || variant.has_reader != bool(read)) {
            continue;
        }
        if (std::ranges::all_of(variant.constants, [&](const auto& entry) {
                const auto& [location, value] = entry;
                return sample(location.first, location.second) == value;
            })) {
            variant.used = true;
            return &variant.shader;
        }
    }
    Constants dependencies;
    TranslateRequest request{source.isa, source.stage, source.code, source.header, facts, caps};
    if (read) {
        request.read_constant = [&](u32 bank, u32 offset) {
            const auto value = sample(bank, offset);
            dependencies[{bank, offset}] = value;
            return value;
        };
    }
    ++translations;
    auto result = Translate(request);
    if (!result) {
        return std::unexpected(std::move(result.error()));
    }
    const auto& variant = source.variants.emplace_back(
        Variant{facts, caps, bool(read), std::move(dependencies), CachedShader(std::move(*result))});
    dirty = true;
    return &variant.shader;
}

} // namespace lichii::gpu::shader
