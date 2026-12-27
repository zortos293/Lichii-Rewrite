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
constexpr i32 k1D = 0, k2D = 1, k3D = 2, k2DArray = 4, k2DMultisample = 5;

Format PixelFormat(i32 format) {
    switch (format) {
    case 0x25:
        return Format::Rgba8Unorm;
    case 0x27:
        return Format::Rgba8Uint;
    case 0x28:
        return Format::Rgba8Sint;
    case 0x9a:
        return Format::Bgra8Unorm;
    case 0x34:
        return Format::D32Float;
    case 0x35:
        return Format::D24UnormS8Uint;
    default:
        return Format::Undefined;
    }
}

bool Depth(Format format) {
    return format == Format::D32Float || format == Format::D24UnormS8Uint;
}

bool Compatible(Format view, Format parent) {
    return view == parent || (!Depth(view) && !Depth(parent) && view != Format::Undefined);
}

u8 Tile(u32 units) {
    return static_cast<u8>(std::bit_width(std::clamp(units, 1u, 16u)) - 1);
}

std::optional<u32> FormatWord(Format format, std::array<u8, 4> swizzle) {
    u32 base{};
    switch (format) {
    case Format::Rgba8Unorm:
        base = 0x58d24908;
        break;
    case Format::Bgra8Unorm:
        base = 0x54e24908;
        break;
    case Format::D32Float:
        base = 0x7017ffaf;
        break;
    default:
        return {};
    }
    u32 word = base & 0x7ffff;
    for (u32 i = 0; i < swizzle.size(); ++i) {
        const u32 channel = swizzle[i];
        if (channel > 5) {
            return {};
        }
        const u32 source = channel == 0 ? 0 : channel == 1 ? 7 : (base >> (19 + (channel - 2) * 3)) & 7;
        word |= source << (19 + i * 3);
    }
    return word;
}

} // namespace

std::expected<TextureStorage, Error> DescribeTexture(const TextureBuilder& b) {
    constexpr auto kCompressible = TextureBuilder::kCompressible;
    const auto format = PixelFormat(b.format);
    const auto block = BlockFor(format);
    if (!block || (b.samples && b.target != k2DMultisample) || b.gl_name ||
        (format == Format::D24UnormS8Uint && (b.flags & (kCompressible | kLinear | kLinearTarget))) ||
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
    case k2DMultisample:
        if (b.samples != 4 || format != Format::Rgba8Unorm || depth != 1 || b.levels != 1 || b.flags ||
            b.packaged_layout || b.stride) {
            return std::unexpected(Error::Unsupported);
        }
        view.samples = 4;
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
        if (b.target == k2D || b.target == k2DArray || b.target == k2DMultisample) {
            if (b.packaged_layout) {
                layout.log2_block_height = static_cast<u8>(b.packaged_layout & 15);
            } else if (!(b.flags & kMinimal)) {
                const auto rows = view.samples == 4 ? height * 2 : height;
                layout.log2_block_height = Tile(rows * 3 / 16);
            }
        } else if (b.target == k3D && !(b.flags & kMinimal)) {
            layout.log2_block_depth = Tile(depth + depth / 2);
        }
        const bool compressed = b.flags & kCompressible;
        if (format == Format::D24UnormS8Uint) {
            kind = 0x46;
        } else if (format == Format::D32Float) {
            kind = compressed ? 0x86 : 0x7b;
        } else {
            kind = compressed ? 0xdb : 0xfe;
        }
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
    const auto zcull = Depth(format) ? 0xe0 + 0x20 * tiles : 0;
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
    if (image.samples != 1 && v->set) {
        return std::unexpected(Error::Unsupported);
    }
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
        if (!Compatible(format, image.format)) {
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

std::expected<TextureDescriptor, Error> Textures::Descriptor(u64 address, u64 view, bool image,
                                                             const Recorder& recorder) const {
    using V = TextureView;
    const auto* texture = Find(address);
    if (!texture) {
        return std::unexpected(Error::InvalidObject);
    }
    const auto& b = texture->builder;
    const auto* pool = recorder.FindPool(b.pool);
    if (!pool || pool->id != b.pool_id) {
        return std::unexpected(Error::InvalidObject);
    }
    const auto v = view ? memory_.Read<V>(view) : std::optional{V{}};
    if (!v) {
        return std::unexpected(Error::InvalidMemory);
    }
    const auto& parent = texture->image.value;
    if (parent.samples != 1) {
        return std::unexpected(Error::Unsupported);
    }
    const auto selection = v->Select(parent);
    if (!selection) {
        return std::unexpected(selection.error());
    }
    const auto target = v->Has(V::kTarget) ? v->target : b.target;
    const auto format = v->Has(V::kFormat) ? PixelFormat(v->format) : parent.format;
    const auto swizzle = v->Has(V::kSwizzle) ? v->swizzle : b.swizzle;
    const auto word = FormatWord(format, swizzle);
    if (!word || !Compatible(format, parent.format) || (v->Has(V::kMode) && (v->set >> 6) != 0) ||
        parent.levels > 16 ||
        (target != b.target && !(b.target == k2DArray && target == k2D && selection->layer_count == 1))) {
        return std::unexpected(Error::Unsupported);
    }
    const u32 layer = v->Has(V::kLayers) ? v->layer : 0;
    const u64 gpu = texture->gpu_address + layer * parent.layer_stride;
    if (gpu >> 48) {
        return std::unexpected(Error::Unsupported);
    }
    const auto last = parent.levels - 1;
    const auto high = v->Has(V::kLevels) && v->levels ? selection->mip + v->levels - 1 : last;
    const u32 depth = target == k2DArray ? selection->layer_count : parent.extent.depth;
    std::array<u32, 8> tic{};
    tic[0] = *word;
    tic[1] = static_cast<u32>(gpu);
    tic[2] = static_cast<u32>(gpu >> 32) | ((layer >> 3) & 31) << 16 | (layer >> 8) << 29;
    tic[4] = (parent.extent.width - 1) | (layer & 7) << 16 | 7u << 29;
    tic[5] = (parent.extent.height - 1) | (depth - 1) << 16 | 1u << 31;
    tic[7] = selection->mip | high << 4;
    if (const auto* linear = std::get_if<Linear>(&parent.layout)) {
        const u64 pitch = linear->row_pitch >> 5;
        if (pitch > 0xffff || last) {
            return std::unexpected(Error::Unsupported);
        }
        tic[2] |= 2u << 21;
        tic[3] = static_cast<u32>(pitch);
        tic[4] |= 7u << 23;
    } else {
        const auto block = std::get<BlockLinear>(parent.layout);
        const u32 type = target == k2DArray ? 5 : static_cast<u32>(target);
        tic[2] |= 3u << 21 | u32{image} << 24;
        tic[3] = u32{block.log2_block_height} << 3 | u32{block.log2_block_depth} << 6 | 7u << 16 | last << 28;
        tic[4] |= type << 23 | 1u << 27;
        tic[6] = 2u << 23 | 1u << 25;
    }
    TextureDescriptor descriptor{tic, {}};
    if (!image && b.target == k2D && target == k2D && format == parent.format && !Depth(format) &&
        swizzle == TextureBuilder{}.swizzle && !selection->mip && high == last && !layer &&
        selection->layer_count == parent.layers) {
        descriptor.sampled = parent;
    }
    return descriptor;
}

} // namespace lichii::gpu::nvn
