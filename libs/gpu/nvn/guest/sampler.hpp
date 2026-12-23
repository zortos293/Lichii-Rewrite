// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// Ported from nxnative (MIT), Copyright (c) 2026 seedds: dm/gfx/nvn/nvn_obj.h
// NVN enum values: Copyright (c) 2020 h1k421 (MIT)
#pragma once

#include <array>

#include "base/types.hpp"

namespace lichii::gpu::nvn {

struct SamplerState {
    u8 min_filter{1}, mag_filter{1}, wrap_s{1}, wrap_t{1}, wrap_r{1};
    u8 compare_mode{}, compare_func{2}, reduction{};
    f32 lod_min{}, lod_max{1000}, lod_bias{}, anisotropy{1}, lod_snap{};
    std::array<u32, 4> border{};

    bool operator==(const SamplerState&) const = default;
};

struct SamplerBuilder {
    SamplerState state;
    u32 device_generation;
};

struct Sampler {
    u32 magic;
    SamplerState state;
};

static_assert(sizeof(SamplerBuilder) == 0x30);
static_assert(sizeof(Sampler) == 0x30);

} // namespace lichii::gpu::nvn
