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
};

[[nodiscard]] std::expected<Layout, TransferError> DescribeMip(const ImageView& view, u32 mip = 0);

} // namespace lichii::gpu::image
