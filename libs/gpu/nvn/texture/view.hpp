// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// Ported from nxnative (MIT), Copyright (c) 2026 seedds: dm/gfx/nvn/nvn_obj.h
#pragma once

#include "gpu/nvn/texture/texture.hpp"

namespace lichii::gpu::nvn {

struct TextureView {
    static constexpr u8 kLevels = 1, kLayers = 2, kFormat = 4, kTarget = 8, kSwizzle = 16, kMode = 32;
    u8 set{}, target{}, level{}, levels{};
    u16 format{}, layer{}, layers{};
    std::array<u8, 4> swizzle{};
    u16 reserved{};

    bool Has(u8 part) const { return (set & part) != 0; }
    bool operator==(const TextureView& b) const {
        return set == b.set && (!Has(kLevels) || (level == b.level && levels == b.levels)) &&
               (!Has(kLayers) || (layer == b.layer && layers == b.layers)) &&
               (!Has(kFormat) || format == b.format) && (!Has(kTarget) || target == b.target) &&
               (!Has(kSwizzle) || swizzle == b.swizzle);
    }

    struct Selection {
        u64 offset, size;
        u32 mip, layer_count;
    };
    [[nodiscard]] std::expected<Selection, Error> Select(const ImageView& image) const;
};
static_assert(sizeof(TextureView) == 16);

} // namespace lichii::gpu::nvn
