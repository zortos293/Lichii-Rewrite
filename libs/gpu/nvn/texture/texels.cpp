// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// Ported from nxnative (MIT), Copyright (c) 2026 seedds: dm/gfx/nvn/hle_nvn.c
// Copyright (c) 2020 h1k421
#include "gpu/nvn/texture/texture.hpp"

#include <algorithm>
#include <bit>
#include <utility>

#include "gpu/image/layout.hpp"
#include "gpu/nvn/api/bindings.hpp"

namespace lichii::gpu::nvn {
namespace {

struct CopyRegion {
    i32 x, y, z, width, height, depth;
};
static_assert(sizeof(CopyRegion) == 24);

struct SurfaceInfo {
    u32 width, height;
    u64 color;
    u32 layout, pitch, handle, offset, kind, block_height;
    u64 reserved{}, flags{1ull << 63}, size{};
    std::array<u64, 3> tail{};
};
static_assert(sizeof(SurfaceInfo) == 0x58);

struct Strides {
    u64 row, slice, span;
};

std::optional<Strides> DescribeStrides(u64 width, u64 height, u64 depth, i64 row, i64 slice) {
    if (row < 0 || slice < 0) {
        return {};
    }
    const auto pitch = row ? static_cast<u64>(row) : width;
    u64 plane{};
    if (pitch < width || __builtin_mul_overflow(pitch, height, &plane)) {
        return {};
    }
    const auto last = plane - pitch + width;
    const auto stride = slice ? static_cast<u64>(slice) : plane;
    u64 span{};
    if (stride < last || __builtin_mul_overflow(stride, depth - 1, &span) ||
        __builtin_add_overflow(span, last, &span)) {
        return {};
    }
    return Strides{pitch, stride, span};
}

} // namespace

Result Textures::NvRmSurface(const Texture& texture, const Pool& pool, u64 output) const {
    const auto& image = texture.image.value;
    const auto layout = image::DescribeMip(image);
    if (!layout || image.samples != 1 || !std::in_range<u32>(layout->pitch) ||
        !std::in_range<u32>(image.storage.offset) ||
        (image.format != Format::Rgba8Unorm && image.format != Format::Bgra8Unorm)) {
        return std::unexpected(Error::Unsupported);
    }
    const auto block = layout->block_height;
    const bool rgba = image.format == Format::Rgba8Unorm;
    const u64 color =
        api55_minor_ >= 15 ? (rgba ? 0x200a62120 : 0x201a22120) : (rgba ? 0x200532120 : 0x200d12120);
    const u64 size = layout->pitch * layout->padded_rows;
    if (!std::in_range<u32>(size)) {
        return std::unexpected(Error::Unsupported);
    }
    const SurfaceInfo info{.width = image.extent.width,
                           .height = image.extent.height,
                           .color = color,
                           .layout = block ? 3u : 1u,
                           .pitch = static_cast<u32>(layout->pitch),
                           .handle = pool.description.native_handle,
                           .offset = static_cast<u32>(image.storage.offset),
                           .kind = block ? 0xfeu : 0u,
                           .block_height = block ? static_cast<u32>(std::countr_zero(block)) : 0u,
                           .size = size};
    if (!memory_.Write(output, info)) {
        return std::unexpected(Error::InvalidMemory);
    }
    return 0;
}

Result Textures::Texels(Function fn, const Pool& pool, u64 texture, u64 view, u64 region, u64 data, i64 row,
                        i64 slice) const {
    using enum Function;
    const auto surface = Surface(texture, view);
    if (!surface) {
        return std::unexpected(surface.error());
    }
    const auto rect = memory_.Read<CopyRegion>(region);
    if (!rect) {
        return std::unexpected(Error::InvalidMemory);
    }
    const auto& image = surface->value;
    if (image.samples != 1) {
        return std::unexpected(Error::Unsupported);
    }
    const auto [x, y, z, w, h, d] = *rect;
    if (x < 0 || y < 0 || z < 0 || w <= 0 || h <= 0 || d <= 0 || i64{x} + w > image.extent.width ||
        i64{y} + h > image.extent.height || i64{z} + d > std::max(image.layers, image.extent.depth)) {
        return std::unexpected(Error::InvalidState);
    }
    const GuestRange storage{pool.description.storage.address + image.storage.offset, image.storage.size};
    if (fn == TextureFlushTexels || fn == TextureInvalidateTexels) {
        if (fn == TextureFlushTexels ? memory_.View(storage).empty() : memory_.ReadBytes(storage).empty()) {
            return std::unexpected(Error::InvalidMemory);
        }
        return 0;
    }
    const auto layout = image::DescribeMip(image);
    if (!layout) {
        return std::unexpected(Error::InvalidState);
    }
    const auto width = static_cast<u64>(w) * layout->texel_bytes;
    const auto strides = DescribeStrides(width, static_cast<u64>(h), static_cast<u64>(d), row, slice);
    if (!strides) {
        return std::unexpected(Error::InvalidState);
    }
    const GuestRange linear{data, strides->span};
    const bool write = fn == TextureWriteTexels || fn == TextureWriteTexelsStrided;
    const auto source = memory_.ReadBytes(write ? linear : storage);
    const auto dest = memory_.View(write ? storage : linear);
    if (source.empty() || dest.empty() ||
        (data < storage.address + storage.size && storage.address < data + linear.size)) {
        return std::unexpected(Error::InvalidMemory);
    }
    for (i32 plane = 0; plane < d; ++plane) {
        const auto index = static_cast<u64>(z + plane);
        for (i32 line = 0; line < h; ++line) {
            const auto packed =
                static_cast<u64>(plane) * strides->slice + static_cast<u64>(line) * strides->row;
            for (u64 at = 0; at < width;) {
                const auto column = static_cast<u64>(x) * layout->texel_bytes + at;
                const auto run = layout->block_height ? std::min(width - at, 16 - column % 16) : width;
                const auto offset =
                    index * image.layer_stride +
                    layout->ByteOffset(column, static_cast<u64>(y + line), image.layers > 1 ? 0 : index);
                std::memcpy(dest.data() + (write ? offset : packed + at),
                            source.data() + (write ? packed + at : offset), run);
                at += run;
            }
        }
    }
    return 0;
}

} // namespace lichii::gpu::nvn
