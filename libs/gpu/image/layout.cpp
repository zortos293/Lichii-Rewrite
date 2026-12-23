// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2025 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project
// Copyright (c) 2026 seedds
// Copyright (C) 2018-2020 fincs

#include "gpu/image/layout.hpp"

#include <algorithm>
#include <bit>

namespace lichii::gpu::image {
namespace {

constexpr u64 DivUp(u64 n, u64 unit) {
    return (n + unit - 1) / unit;
}

constexpr u64 Align(u64 n, u64 unit) {
    return DivUp(n, unit) * unit;
}

constexpr u32 BlockSize(u64 units, u8 shift) {
    return std::bit_ceil(static_cast<u32>(std::min<u64>(units, 1u << shift)));
}

} // namespace

std::expected<Layout, TransferError> DescribeMip(const ImageView& view, u32 mip) {
    using enum TransferError;
    const auto format = BlockFor(view.format);
    if (!format) {
        return std::unexpected(UnsupportedFormat);
    }
    const auto [width, height, slices] = view.extent;
    if (!width || !height || !slices) {
        return std::unexpected(InvalidExtent);
    }
    const auto levels = static_cast<u32>(std::bit_width(std::max({width, height, slices})));
    if (mip >= view.levels || !view.layers || view.base_mip >= levels ||
        view.levels > levels - view.base_mip) {
        return std::unexpected(InvalidSubresource);
    }
    const auto* linear = std::get_if<Linear>(&view.layout);
    const auto* block = std::get_if<BlockLinear>(&view.layout);
    if ((linear && (view.base_mip || view.levels != 1)) ||
        (block && (block->log2_block_height > 5 || block->log2_block_depth > 5 ||
                   (block->gob_order != GobOrder::Maxwell && block->gob_order != GobOrder::Ampere)))) {
        return std::unexpected(InvalidLayout);
    }
    if (view.samples != 1 && ((view.samples != 2 && view.samples != 4 && view.samples != 8) || linear ||
                              slices != 1 || view.levels != 1 || view.base_mip || format->width != 1)) {
        return std::unexpected(UnsupportedSamples);
    }
    const u64 sx = view.samples == 8 ? 4 : view.samples >= 2 ? 2 : 1;
    const u64 sy = view.samples >= 4 ? 2 : 1;
    u64 chain = 0;
    u64 alignment = 1;
    Layout result;
    for (u32 level = 0; level < view.base_mip + view.levels; ++level) {
        Layout current;
        current.offset = chain;
        current.texel_bytes = format->bytes;
        current.row_bytes = DivUp(std::max(1u, width >> level) * sx, format->width) * format->bytes;
        current.rows = DivUp(std::max(1u, height >> level) * sy, format->height);
        current.depth = std::max(1u, slices >> level);
        auto padded_depth = current.depth;
        if (linear) {
            if (linear->row_pitch < current.row_bytes) {
                return std::unexpected(InvalidLayout);
            }
            current.pitch = linear->row_pitch;
            current.padded_rows = current.rows;
        } else {
            current.order = block->gob_order;
            current.block_height = BlockSize(DivUp(current.rows, 8), block->log2_block_height);
            current.block_depth = BlockSize(current.depth, block->log2_block_depth);
            current.pitch = Align(current.row_bytes, 64);
            current.padded_rows = Align(current.rows, 8 * current.block_height);
            padded_depth = Align(current.depth, current.block_depth);
            if (!level) {
                alignment = 512 * current.block_height * current.block_depth;
            }
        }
        if (__builtin_mul_overflow(current.pitch, current.padded_rows, &current.guest_bytes) ||
            __builtin_mul_overflow(current.guest_bytes, padded_depth, &current.guest_bytes) ||
            __builtin_add_overflow(chain, current.guest_bytes, &chain)) {
            return std::unexpected(Overflow);
        }
        if (level == view.base_mip + mip) {
            result = current;
        }
    }
    result.chain_bytes = chain;
    result.layer_stride = Align(chain, alignment);
    if (result.layer_stride < chain) {
        return std::unexpected(Overflow);
    }
    return result;
}

} // namespace lichii::gpu::image
