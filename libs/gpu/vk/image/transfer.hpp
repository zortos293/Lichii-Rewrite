#pragma once

#include "gpu/image/layout.hpp"

#include <expected>

namespace lichii::gpu::vk {

using image::TransferError;

class ImageTransfer : private image::Layout {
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
    explicit ImageTransfer(const image::Layout& layout) : Layout{layout} {}

    template <class Guest, class Host>
    std::expected<void, TransferError> Copy(std::span<Guest> storage, std::span<Host> staging) const;

    u64 staging_bytes{}, stencil_offset{};
};

} // namespace lichii::gpu::vk
