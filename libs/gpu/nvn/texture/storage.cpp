// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// Copyright (c) 2026 seedds
// Copyright (C) 2018-2020 fincs
// Copyright (c) 2020 h1k421
#include "gpu/nvn/texture/texture.hpp"

#include <algorithm>
#include <bit>

#include "gpu/image/layout.hpp"
#include "gpu/nvn/texture/view.hpp"

namespace lichii::gpu::nvn {
namespace {

constexpr i32 kDisplay = 1, kLinear = 0x10, kLinearTarget = 0x40, kMinimal = 0x200;
constexpr i32 k1D = 0, k2D = 1, k3D = 2, k2DArray = 4;

Format PixelFormat(i32 format) {
    switch (format) {
    case 0x25:
        return Format::Rgba8Unorm;
    case 0x9a:
        return Format::Bgra8Unorm;
    case 0x34:
        return Format::D32Float;
    default:
        return Format::Undefined;
    }
}

u8 Tile(u32 units) {
    return static_cast<u8>(std::bit_width(std::clamp(units, 1u, 16u)) - 1);
}

} // namespace

std::expected<TextureStorage, Error> DescribeTexture(const TextureBuilder& b) {
    constexpr auto kCompressible = TextureBuilder::kCompressible;
    const auto format = PixelFormat(b.format);
    const auto block = BlockFor(format);
    if (!block || b.samples || b.gl_name ||
        (b.flags & ~(kDisplay | kCompressible | kLinear | kLinearTarget | kMinimal))) {
        return std::unexpected(Error::Unsupported);
    }
    if (b.width < 1 || b.height < 1 || b.depth < 1 || b.levels < 1 || b.width > 16384 || b.height > 16384 ||
        b.depth > 2048 || b.stride < 0) {
        return std::unexpected(Error::InvalidState);
    }
    const auto width = static_cast<u32>(b.width);
    const auto height = static_cast<u32>(b.height);
    const auto depth = static_cast<u32>(b.depth);
    ImageView view{{}, format, {width, height}, BlockLinear{}};
    view.levels = static_cast<u32>(b.levels);
    switch (b.target) {
    case k1D:
        view.extent.height = 1;
        break;
    case k2D:
        break;
    case k2DArray:
        view.layers = depth;
        break;
    case k3D:
        view.extent.depth = depth;
        break;
    default:
        return std::unexpected(Error::Unsupported);
    }
    u64 alignment = 512;
    u32 kind = 0;
    if (b.flags & (kLinear | kLinearTarget)) {
        if (b.target != k2D || b.packaged_layout || (b.flags & (kCompressible | kMinimal))) {
            return std::unexpected(Error::Unsupported);
        }
        alignment = b.flags & kLinearTarget ? 128 : 32;
        const u64 row = width * block->bytes;
        const u64 pitch = b.stride ? static_cast<u64>(b.stride) : (row + alignment - 1) & ~(alignment - 1);
        if (pitch % alignment) {
            return std::unexpected(Error::InvalidState);
        }
        view.layout = Linear{pitch};
    } else {
        auto& layout = std::get<BlockLinear>(view.layout);
        if (b.target == k2D || b.target == k2DArray) {
            if (b.packaged_layout) {
                layout.log2_block_height = static_cast<u8>(b.packaged_layout & 15);
            } else if (!(b.flags & kMinimal)) {
                layout.log2_block_height = Tile(height * 3 / 16);
            }
        } else if (b.target == k3D && !(b.flags & kMinimal)) {
            layout.log2_block_depth = Tile(depth + depth / 2);
        }
        const bool compressed = b.flags & kCompressible;
        kind = format == Format::D32Float ? (compressed ? 0x86 : 0x7b) : (compressed ? 0xdb : 0xfe);
        if (kind != 0xfe) {
            alignment = 65536;
        }
    }
    const auto layout = image::DescribeMip(view);
    if (!layout) {
        return std::unexpected(Error::InvalidState);
    }
    auto bytes = layout->chain_bytes;
    if (b.target == k2DArray) {
        view.layer_stride = layout->layer_stride;
        if (__builtin_mul_overflow(view.layer_stride, view.layers, &bytes)) {
            return std::unexpected(Error::LimitExceeded);
        }
    }
    if (__builtin_add_overflow(bytes, alignment - 1, &bytes)) {
        return std::unexpected(Error::LimitExceeded);
    }
    view.storage.size = bytes & ~(alignment - 1);
    const auto tiles = u64{(width + 31) / 32} * ((height + 31) / 32) * depth;
    const auto zcull = format == Format::D32Float ? 0xe0 + 0x20 * tiles : 0;
    return TextureStorage{view, alignment, kind, zcull};
}

std::expected<TextureView::Selection, Error> TextureView::Select(const ImageView& parent) const {
    const u32 mip = Has(kLevels) ? level : 0;
    const u32 first = Has(kLayers) ? layer : 0;
    if (mip >= parent.levels || (Has(kLevels) && levels > parent.levels - mip) || first >= parent.layers ||
        (Has(kLayers) && layers > parent.layers - first)) {
        return std::unexpected(Error::InvalidState);
    }
    const auto layout = image::DescribeMip(parent, mip);
    u64 offset{};
    if (!layout || __builtin_mul_overflow(first, parent.layer_stride, &offset) ||
        __builtin_add_overflow(offset, layout->offset, &offset) || offset > parent.storage.size ||
        layout->guest_bytes > parent.storage.size - offset) {
        return std::unexpected(Error::InvalidState);
    }
    return Selection{offset, layout->guest_bytes, mip,
                     Has(kLayers) && layers ? layers : parent.layers - first};
}

std::expected<Pinned<ImageView>, Error> Textures::Surface(u64 address, u64 view) const {
    const auto* texture = Find(address);
    if (!texture) {
        return std::unexpected(Error::InvalidObject);
    }
    const auto v = view ? memory_.Read<TextureView>(view) : std::optional{TextureView{}};
    if (!v) {
        return std::unexpected(Error::InvalidMemory);
    }
    auto surface = texture->image;
    auto& image = surface.value;
    const auto selection = v->Select(image);
    if (!selection) {
        return std::unexpected(selection.error());
    }
    const auto target = texture->builder.target;
    if ((v->Has(TextureView::kTarget) && v->target != target &&
         !(target == k2DArray && v->target == k2D && selection->layer_count == 1)) ||
        (v->Has(TextureView::kMode) && (v->set >> 6) != 0)) {
        return std::unexpected(Error::Unsupported);
    }
    if (v->Has(TextureView::kFormat)) {
        const auto format = PixelFormat(v->format);
        if (format == Format::Undefined ||
            (format == Format::D32Float) != (image.format == Format::D32Float)) {
            return std::unexpected(Error::Unsupported);
        }
        image.format = format;
    }
    image.storage.offset += selection->offset;
    image.storage.size = selection->size + (selection->layer_count - 1) * image.layer_stride;
    image.extent.width = std::max(1u, image.extent.width >> selection->mip);
    image.extent.height = std::max(1u, image.extent.height >> selection->mip);
    image.extent.depth = std::max(1u, image.extent.depth >> selection->mip);
    image.levels = 1;
    image.layers = selection->layer_count;
    if (image.layers == 1) {
        image.layer_stride = 0;
    }
    return surface;
}

} // namespace lichii::gpu::nvn
