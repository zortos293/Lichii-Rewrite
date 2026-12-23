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
    if (resource.set != (stage == kEvaluationStage ? 3u : static_cast<u32>(stage))) {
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

std::optional<GraphicsModule> Compile(const ProgramStage& stage, shader::HostCaps caps,
                                      shader::PipelineFacts facts) {
    const auto request = stage.Request(caps, facts);
    if (!request) {
        return {};
    }
    auto translated = shader::Translate(*request);
    if (!translated) {
        return {};
    }
    GraphicsModule module{std::move(*translated), {}};
    for (auto& resource : module.translated.resources) {
        const auto descriptor =
            LowerBinding(resource, stage.stage == shader::Stage::Vertex     ? 0
                                   : stage.stage == shader::Stage::Fragment ? 1
                                                                            : kEvaluationStage);
        if (!descriptor) {
            return {};
        }
        module.layout.push_back(*descriptor);
    }
    return module;
}

ShaderHash Intern(std::unordered_map<ShaderHash, GraphicsModule>& modules, GraphicsModule module) {
    u64 hash = 14695981039346656037ull;
    for (auto word : module.translated.spirv) {
        hash = (hash ^ word) * 1099511628211ull;
    }
    for (;; ++hash) {
        const auto [it, added] = modules.try_emplace(ShaderHash{hash}, std::move(module));
        const auto& saved = it->second;
        if (added || (saved.translated.spirv == module.translated.spirv && saved.layout == module.layout &&
                      bool(saved.pre_raster) == bool(module.pre_raster) &&
                      (!saved.pre_raster || (saved.pre_raster->caps == module.pre_raster->caps &&
                                             saved.pre_raster->source == module.pre_raster->source)))) {
            return it->first;
        }
    }
}

} // namespace

std::expected<BindProgram, Error> Guest::BindGraphics(u64 address, i32 stages) {
    if (stages < 1 || (static_cast<u32>(stages) & ~kGraphicsStageMask)) {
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
            auto module = Compile(stage, *caps, {});
            if (!module) {
                return std::unexpected(Error::Unsupported);
            }
            if (stage.stage != shader::Stage::Fragment) {
                module->pre_raster = std::make_unique<PreRasterVariants>(stage, *caps);
            }
            stage.translated = Intern(modules_, std::move(*module));
        }
        bind.stages[i] = stage.translated;
        if (stage.feedback) {
            bind.feedback_stride = stage.feedback->stride;
        }
    }
    return bind;
}

std::optional<ShaderHash> Guest::SpecializePreRaster(ShaderHash base, shader::ViewportSwizzle axes,
                                                     bool last) {
    auto& stage = *modules_.at(base).pre_raster;
    const auto key = std::pair{axes, last};
    if (const auto it = stage.variants.find(key); it != stage.variants.end()) {
        return it->second;
    }
    auto module = Compile(stage.source, stage.caps, {.viewport_swizzle = axes, .last_pre_raster = last});
    if (!module) {
        return {};
    }
    const auto hash = Intern(modules_, std::move(*module));
    stage.variants.emplace(key, hash);
    return hash;
}

std::optional<ProgramKey> Guest::RegisterGraphics(const GraphicsShaders& shaders) {
    if (const auto it = graphics_.find(shaders); it != graphics_.end()) {
        return it->second;
    }
    const ProgramKey key{(u64{1} << 63) | graphics_.size()};
    const auto hashes = Hashes(shaders);
    const auto& vertex = modules_.at(hashes.front()).translated;
    const auto& fragment = modules_.at(hashes.back()).translated;
    const Program program{key, hashes};
    const auto registered =
        hashes.size() == 2 ? renderer_.RegisterGraphics(program, vertex, fragment, kGraphicsPushBytes)
                           : renderer_.RegisterPatches(program, vertex, modules_.at(hashes[1]).translated,
                                                       fragment, kGraphicsPushBytes);
    if (!registered) {
        return {};
    }
    graphics_.emplace(shaders, key);
    return key;
}

} // namespace lichii::gpu::nvn
