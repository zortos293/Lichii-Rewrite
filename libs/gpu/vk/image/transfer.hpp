#pragma once

#include "gpu/draw_state/resources.hpp"

#include <expected>

namespace lichii::gpu::vk {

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

class ImageTransfer {
public:
    [[nodiscard]] static std::expected<ImageTransfer, TransferError> Plan(const ImageView& view, u32 mip = 0,
                                                                          u32 layer = 0);

    [[nodiscard]] u64 Offset() const { return offset; }
    [[nodiscard]] u64 GuestBytes() const { return guest_bytes; }
    [[nodiscard]] u64 StagingBytes() const { return staging_bytes; }
    [[nodiscard]] u64 StencilOffset() const { return stencil_offset; }

    [[nodiscard]] std::expected<void, TransferError> Upload(std::span<const std::byte> storage,
                                                            std::span<std::byte> staging) const;
    [[nodiscard]] std::expected<void, TransferError> Download(std::span<const std::byte> staging,
                                                              std::span<std::byte> storage) const;

private:
    ImageTransfer() = default;

    template <class Guest, class Host>
    std::expected<void, TransferError> Copy(std::span<Guest> storage, std::span<Host> staging) const;

    u64 offset{}, guest_bytes{}, staging_bytes{}, stencil_offset{};
    u64 row_bytes{}, rows{}, depth{}, pitch{}, padded_rows{};
    u32 block_height{}, block_depth{}, texel_bytes{};
    GobOrder order{};
};

} // namespace lichii::gpu::vk
