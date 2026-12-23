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

ShaderHash Intern(std::unordered_map<ShaderHash, shader::Translated>& modules, shader::Translated module) {
    u64 hash = 14695981039346656037ull;
    for (auto word : module.spirv) {
        hash = (hash ^ word) * 1099511628211ull;
    }
    for (;; ++hash) {
        const auto [it, added] = modules.try_emplace(ShaderHash{hash}, std::move(module));
        if (added || it->second.spirv == module.spirv) {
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
            auto module = shader::Translate(*request);
            if (!module || !module->resources.empty()) {
                return std::unexpected(Error::Unsupported);
            }
            stage.translated = Intern(modules_, std::move(*module));
        }
        bind.stages[i] = stage.translated;
    }
    return bind;
}

std::optional<ProgramKey> Guest::RegisterGraphics(GraphicsPair pair) {
    if (const auto it = graphics_.find(pair); it != graphics_.end()) {
        return it->second;
    }
    const ProgramKey key{(u64{1} << 63) | graphics_.size()};
    if (!renderer_.RegisterGraphics({key, pair}, modules_.at(pair[0]), modules_.at(pair[1]),
                                    kGraphicsPushBytes)) {
        return {};
    }
    graphics_.emplace(pair, key);
    return key;
}

} // namespace lichii::gpu::nvn
