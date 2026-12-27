#pragma once

#include "gpu/vk/buffer/buffers.hpp"
#include "gpu/vk/image/transfer.hpp"

namespace lichii::gpu::vk {

struct BufferRows {
    BufferRange buffer;
    u64 pitch;
    bool mirror_y;
    u32 z;
};

class HostBuffer {
public:
    explicit HostBuffer(Device& device) : device_{device} {}
    HostBuffer(const HostBuffer&) = delete;
    HostBuffer& operator=(const HostBuffer&) = delete;
    ~HostBuffer();

    void Create(u64 size, VkBufferUsageFlags usage);
    void Flush() const;
    void Invalidate() const;
    VkBuffer Handle() const { return buffer_; }
    std::span<std::byte> Bytes() const { return bytes_; }

private:
    Device& device_;
    VkBuffer buffer_{};
    VkMappedMemoryRange mapped_{};
    std::span<std::byte> bytes_;
};

class Target {
public:
    explicit Target(Device& device) : device_{device} {}
    Target(const Target&) = delete;
    Target& operator=(const Target&) = delete;
    ~Target();

    void Create(Buffers& buffers, const ImageView& image, VkImageUsageFlags usage,
                std::optional<std::array<f32, 2>> stencil_bounds = {});
    void CreateNullSample(VkCommandBuffer commands);
    void UploadFramebuffer(VkCommandBuffer commands, const ImageView& image,
                           std::span<const std::byte> bytes);
    void Upload(Buffers& buffers, VkCommandBuffer commands, Rect region = {},
                std::optional<BufferRows> source = {});
    void Transition(VkCommandBuffer commands, VkImageLayout layout);
    void BeginColor(VkCommandBuffer commands, VkRect2D area, const VkClearColorValue* clear = nullptr,
                    Target* depth = nullptr);
    void Readback(VkCommandBuffer commands, u8 color_mask = 0xf);
    void Readback(VkCommandBuffer commands, Rect region, BufferRows destination);
    void Blit(VkCommandBuffer commands, Target& source, Rect from, Rect to, bool mirror_x, bool mirror_y);
    void Commit(Buffers& buffers);

    VkImage Image() const { return image_; }
    VkImageView View() const { return view_; }
    VkImageSubresourceRange Range() const {
        return {copies_[0].imageSubresource.aspectMask | copies_[1].imageSubresource.aspectMask, 0, 1, 0, 1};
    }

private:
    void CreateImage(Format format, Extent extent, VkImageUsageFlags usage);
    void CopyToImage(VkCommandBuffer commands);
    VkRenderingAttachmentInfo Attachment(VkCommandBuffer commands, VkImageLayout layout);

    Device& device_;
    BufferRange storage_{};
    std::optional<ImageTransfer> transfer_;
    std::optional<std::array<f32, 2>> stencil_bounds_;
    std::array<VkBufferImageCopy, 2> copies_{};
    u32 copy_count_{1};
    VkImage image_{};
    VkImageView view_{};
    VkImageLayout layout_{};
    VkDeviceMemory memory_{};
    HostBuffer staging_{device_};
    std::optional<BufferRows> destination_;
    u8 write_mask_{};
};

} // namespace lichii::gpu::vk
