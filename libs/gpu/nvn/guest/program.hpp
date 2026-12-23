// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// Ported from nxnative (MIT), Copyright (c) 2026 seedds: dm/gfx/nvn/nvn_obj.h
#pragma once

#include "gpu/nvn/guest/resources.hpp"
#include "gpu/shader/translator.hpp"

namespace lichii::gpu::nvn {

struct ProgramRecord {
    struct Stage {
        u64 data;
        u32 entry;
        u16 constants, pages;
        bool operator==(const Stage&) const = default;
    };
    u32 magic = 0x474f5250;
    u32 reserved{};
    u64 serial{};
    u64 compute{};
    std::array<Stage, 6> stages{};
    bool operator==(const ProgramRecord&) const = default;
};
static_assert(sizeof(ProgramRecord) == 0x78);

struct ProgramStage {
    shader::Stage stage;
    BufferRange source;
    u32 format, code_address;
    bool early_tests, subroutines;
    std::array<u32, 20> header;
    std::vector<std::byte> code, constants, linkage;
    std::optional<shader::FeedbackLayout> feedback{};
    std::optional<shader::Tessellation> tessellation{};
    std::optional<ShaderHash> translated{};
    bool operator==(const ProgramStage&) const = default;

    [[nodiscard]] std::optional<shader::TranslateRequest> Request(shader::HostCaps caps,
                                                                  shader::PipelineFacts facts) const&;
};

struct PreRasterVariants {
    const ProgramStage source;
    const shader::HostCaps caps;
    std::map<std::pair<shader::ViewportSwizzle, bool>, ShaderHash> variants{};
};

struct GraphicsModule {
    shader::Translated translated;
    std::vector<Descriptor> layout;
    std::unique_ptr<PreRasterVariants> pre_raster{};
};

struct GuestProgram {
    ProgramRecord record;
    std::array<std::optional<ProgramStage>, kEvaluationStage + 1> stages{};

    [[nodiscard]] Result SetShaders(Memory memory, MappedResources& resources, u64 address, u64 serial,
                                    i32 count, u64 shaders, bool extended);
    [[nodiscard]] bool Link(Memory memory, i32 count, u64 maps);
};

} // namespace lichii::gpu::nvn
