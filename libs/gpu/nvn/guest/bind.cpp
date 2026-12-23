// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// Ported from nxnative (MIT), Copyright (c) 2026 seedds: dm/gfx/nvn/hle_nvn.c
// NVN enum values: Copyright (c) 2020 h1k421 (MIT)
#include "gpu/nvn/guest/guest.hpp"

#include <algorithm>

namespace lichii::gpu::nvn {
namespace {

std::expected<void, Error> CheckSource(Memory memory, MappedResources& resources,
                                       const ProgramRecord::Stage& record, const ProgramStage& stage) {
    const auto pin = resources.Shader(record.data, stage.source.size);
    if (!pin || pin->value.range.pool != stage.source.pool ||
        pin->value.range.offset != stage.source.offset) {
        return std::unexpected(Error::InvalidObject);
    }
    const auto address = pin->value.pool.description.storage.address + stage.source.offset;
    const auto bytes = memory.ReadBytes({address, stage.source.size});
    if (bytes.empty()) {
        return std::unexpected(Error::InvalidMemory);
    }
    const auto header = std::as_bytes(std::span{stage.header});
    if (!std::ranges::equal(bytes.subspan(record.entry, header.size()), header) ||
        !std::ranges::equal(bytes.subspan(record.entry + header.size(), stage.code.size()), stage.code) ||
        !std::ranges::equal(bytes.last(stage.constants.size()), stage.constants)) {
        return std::unexpected(Error::InvalidState);
    }
    return {};
}

std::optional<i32> HandleSlot(shader::ConstantLocation location) {
    const auto offset = location.byte_offset;
    if (location.bank != 2 || offset < kHandleOffset || offset >= kHandleBytes || offset % sizeof(u64)) {
        return {};
    }
    return static_cast<i32>((offset - kHandleOffset) / sizeof(u64));
}

std::optional<Descriptor> LowerBinding(shader::Resource& resource, i32 stage) {
    if (resource.set != static_cast<u32>(stage)) {
        return {};
    }
    if (const auto* auxiliary = std::get_if<shader::Auxiliary>(&resource.source)) {
        if (stage != 1 || *auxiliary != shader::Auxiliary::ResolutionScale) {
            return {};
        }
        resource.source = shader::UniformBuffer{resource.binding, sizeof(kNativeResolutionScale), false};
        return Descriptor{{ResourceKind::ResolutionScale, stage, 0}, resource.set, resource.binding};
    }
    if (const auto* uniform = std::get_if<shader::UniformBuffer>(&resource.source)) {
        if (uniform->storage_descriptor || !uniform->bytes) {
            return {};
        }
        if (uniform->bank == 2 && uniform->bytes <= kHandleBytes) {
            return Descriptor{{ResourceKind::DriverHandles, stage, 0},
                              resource.set,
                              resource.binding,
                              0,
                              false,
                              uniform->bytes};
        }
        if (uniform->bank >= 3 && uniform->bank < 18) {
            return Descriptor{{ResourceKind::Uniform, stage, static_cast<i32>(uniform->bank - 3)},
                              resource.set,
                              resource.binding,
                              0,
                              false,
                              uniform->bytes};
        }
        return {};
    }
    auto* texture = std::get_if<shader::Texture>(&resource.source);
    if (!texture || !texture->bindless || texture->dimension != 1 || texture->array || texture->multisample ||
        texture->shadow || texture->count != 1 || texture->stride) {
        return {};
    }
    const auto slot = HandleSlot(texture->handle);
    if (!slot) {
        return {};
    }
    Descriptor descriptor{{ResourceKind::Texture, stage, *slot}, resource.set, resource.binding};
    if (const auto* sampler = std::get_if<shader::ConstantLocation>(&texture->sampler)) {
        descriptor.sampler_slot = HandleSlot(*sampler);
        if (!descriptor.sampler_slot || descriptor.sampler_slot == slot) {
            return {};
        }
        texture->sampler = std::monostate{};
    } else if (!std::holds_alternative<std::monostate>(texture->sampler)) {
        return {};
    }
    return descriptor;
}

ShaderHash Intern(std::unordered_map<ShaderHash, GraphicsModule>& modules, GraphicsModule module) {
    u64 hash = 14695981039346656037ull;
    for (auto word : module.translated.spirv) {
        hash = (hash ^ word) * 1099511628211ull;
    }
    for (;; ++hash) {
        const auto [it, added] = modules.try_emplace(ShaderHash{hash}, std::move(module));
        if (added ||
            (it->second.translated.spirv == module.translated.spirv && it->second.layout == module.layout)) {
            return it->first;
        }
    }
}

} // namespace

std::expected<BindProgram, Error> Guest::BindGraphics(u64 address, i32 stages) {
    if (stages < 1 || stages > 3) {
        return std::unexpected(Error::Unsupported);
    }
    BindProgram bind{static_cast<u32>(stages)};
    if (!address) {
        return bind;
    }
    if (!FindProgram(address)) {
        return std::unexpected(Error::InvalidObject);
    }
    auto& program = programs_.at(address);
    for (std::size_t i = 0; i < program.stages.size(); ++i) {
        if (!(bind.mask & (1u << i)) || !program.stages[i]) {
            continue;
        }
        auto& stage = *program.stages[i];
        if (auto checked = CheckSource(memory_, resources_, program.record.stages[i], stage); !checked) {
            return std::unexpected(checked.error());
        }
        if (!stage.translated) {
            const auto caps = renderer_.ShaderCaps(stage.stage);
            if (!caps || stage.early_tests) {
                return std::unexpected(Error::Unsupported);
            }
            const auto request = stage.Request(*caps, {});
            if (!request) {
                return std::unexpected(Error::Unsupported);
            }
            auto translated = shader::Translate(*request);
            if (!translated) {
                return std::unexpected(Error::Unsupported);
            }
            GraphicsModule module{std::move(*translated), {}};
            for (auto& resource : module.translated.resources) {
                const auto descriptor = LowerBinding(resource, static_cast<i32>(i));
                if (!descriptor) {
                    return std::unexpected(Error::Unsupported);
                }
                module.layout.push_back(*descriptor);
            }
            stage.translated = Intern(modules_, std::move(module));
        }
        bind.stages[i] = stage.translated;
        if (stage.feedback) {
            bind.feedback_stride = stage.feedback->stride;
        }
    }
    return bind;
}

std::optional<ProgramKey> Guest::RegisterGraphics(GraphicsPair pair) {
    if (const auto it = graphics_.find(pair); it != graphics_.end()) {
        return it->second;
    }
    const ProgramKey key{(u64{1} << 63) | graphics_.size()};
    if (!renderer_.RegisterGraphics({key, pair}, modules_.at(pair[0]).translated,
                                    modules_.at(pair[1]).translated, kGraphicsPushBytes)) {
        return {};
    }
    graphics_.emplace(pair, key);
    return key;
}

} // namespace lichii::gpu::nvn
