// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2025 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project
// Copyright (c) 2026 seedds
// Copyright (C) 2018-2020 fincs

#include "gpu/vk/image/transfer.hpp"

#include <algorithm>
#include <cstring>
#include <functional>
#include <type_traits>

namespace lichii::gpu::vk {
namespace {

// A GOB contains 64 bytes by 8 rows. T239 swaps address bits 5 and 6.
constexpr u64 GobRun(u64 x, u64 y, GobOrder order) {
    const bool native = order == GobOrder::Ampere;
    return ((x & 32) << 3) | ((y & 4) << 5) | ((y & 1) << 4) | ((x & 16) << (native ? 2 : 1)) |
           ((y & 2) << (native ? 4 : 5));
}

} // namespace

std::expected<ImageTransfer, TransferError> ImageTransfer::Plan(const ImageView& view, u32 mip, u32 layer) {
    using enum TransferError;
    const auto layout = image::DescribeMip(view, mip);
    if (!layout) {
        return std::unexpected(layout.error());
    }
    if (layer >= view.layers) {
        return std::unexpected(InvalidSubresource);
    }
    ImageTransfer result{*layout};
    const auto chain = layout->chain_bytes;
    const u64 last_layer = u64{view.base_layer} + view.layers - 1;
    if (chain > view.storage.size / (last_layer + 1)) {
        return std::unexpected(ShortStorage);
    }
    if (last_layer) {
        const auto stride = view.layer_stride ? view.layer_stride : layout->layer_stride;
        if (stride < chain) {
            return std::unexpected(InvalidLayout);
        }
        if (last_layer > (view.storage.size - chain) / stride) {
            return std::unexpected(ShortStorage);
        }
        result.offset += (u64{view.base_layer} + layer) * stride;
    }
    result.staging_bytes = result.row_bytes * result.rows * result.depth;
    if (view.format == Format::D24UnormS8Uint || view.format == Format::D32FloatS8Uint) {
        const auto texels = result.staging_bytes / result.texel_bytes;
        result.stencil_offset = texels * 4;
        if (__builtin_add_overflow(result.stencil_offset, texels, &result.staging_bytes)) {
            return std::unexpected(Overflow);
        }
    }
    return result;
}

template <class Guest, class Host>
std::expected<void, TransferError> ImageTransfer::Copy(std::span<Guest> storage,
                                                       std::span<Host> staging) const {
    if (offset + guest_bytes > storage.size()) {
        return std::unexpected(TransferError::ShortStorage);
    }
    if (staging_bytes > staging.size()) {
        return std::unexpected(TransferError::ShortStaging);
    }
    auto* guest = storage.data() + offset;
    auto* host = staging.data();
    const std::less<const std::byte*> before;
    if (before(guest, host + staging_bytes) && before(host, guest + guest_bytes)) {
        return std::unexpected(TransferError::Overlap);
    }
    const auto move = [](Guest* g, Host* h, u64 count) {
        if constexpr (std::is_const_v<Guest>) {
            std::memcpy(h, g, count);
        } else {
            std::memcpy(g, h, count);
        }
    };
    const auto run = [&](u64 address, u64 packed, u64 length) {
        if (!stencil_offset) {
            move(guest + address, host + packed, length);
            return;
        }
        // Z24S8 stores stencil first. Z32F_S8 stores it after depth, then three unused bytes.
        const bool d24 = texel_bytes == 4;
        for (u64 i = 0; i < length; i += texel_bytes) {
            const auto texel = (packed + i) / texel_bytes;
            auto* z = host + texel * 4;
            move(guest + address + i + (d24 ? 1 : 0), z, d24 ? 3 : 4);
            move(guest + address + i + (d24 ? 0 : 4), host + stencil_offset + texel, 1);
            if constexpr (std::is_const_v<Guest>) {
                if (d24) {
                    z[3] = std::byte{};
                }
            }
        }
    };
    for (u64 z = 0; z < depth; ++z) {
        for (u64 y = 0; y < rows; ++y) {
            const auto packed = (z * rows + y) * row_bytes;
            if (!block_height) {
                run((z * rows + y) * pitch, packed, row_bytes);
                continue;
            }
            const auto slab = z / block_depth * block_depth * padded_rows * pitch;
            const auto block_row = y / (8 * block_height) * (8 * block_height) * pitch * block_depth;
            const auto gob = ((z % block_depth) * block_height + y / 8 % block_height) * 512;
            for (u64 x = 0; x < row_bytes; x += 16) {
                const auto column = x / 64 * 512 * block_height * block_depth;
                run(slab + block_row + column + gob + GobRun(x, y, order), packed + x,
                    std::min<u64>(16, row_bytes - x));
            }
        }
    }
    return {};
}

std::expected<void, TransferError> ImageTransfer::Upload(std::span<const std::byte> storage,
                                                         std::span<std::byte> staging) const {
    return Copy(storage, staging);
}

std::expected<void, TransferError> ImageTransfer::Download(std::span<const std::byte> staging,
                                                           std::span<std::byte> storage) const {
    return Copy(storage, staging);
}

} // namespace lichii::gpu::vk
