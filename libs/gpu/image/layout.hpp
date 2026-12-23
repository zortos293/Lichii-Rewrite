// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2025 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project
// Copyright (c) 2026 seedds
// Copyright (C) 2018-2020 fincs
#pragma once

#include "gpu/draw_state/resources.hpp"

#include <expected>

namespace lichii::gpu::image {

enum class TransferError : u8 {
    UnsupportedFormat,
    InvalidExtent,
    InvalidSubresource,
    InvalidLayout,
    UnsupportedSamples,
    Overflow,
    ShortStorage,
    ShortStaging,
    Overlap
};

struct Layout {
    u64 offset{}, guest_bytes{}, chain_bytes{}, layer_stride{};
    u64 row_bytes{}, rows{}, depth{}, pitch{}, padded_rows{};
    u32 block_height{}, block_depth{}, texel_bytes{};
    GobOrder order{};

    // A GOB contains 64 bytes by 8 rows. T239 swaps address bits 5 and 6.
    [[nodiscard]] constexpr u64 ByteOffset(u64 x, u64 y, u64 z) const {
        if (!block_height) {
            return (z * rows + y) * pitch + x;
        }
        const auto slab = z / block_depth * block_depth * padded_rows * pitch;
        const auto block_row = y / (8 * block_height) * (8 * block_height) * pitch * block_depth;
        const auto column = x / 64 * 512 * block_height * block_depth;
        const auto gob = ((z % block_depth) * block_height + y / 8 % block_height) * 512;
        const bool native = order == GobOrder::Ampere;
        const auto within = ((x & 32) << 3) | ((y & 4) << 5) | ((y & 1) << 4) |
                            ((x & 16) << (native ? 2 : 1)) | ((y & 2) << (native ? 4 : 5)) | (x & 15);
        return slab + block_row + column + gob + within;
    }
};

[[nodiscard]] std::expected<Layout, TransferError> DescribeMip(const ImageView& view, u32 mip = 0);

} // namespace lichii::gpu::image
