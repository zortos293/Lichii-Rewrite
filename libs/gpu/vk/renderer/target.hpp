#pragma once

#include "gpu/vk/buffer/buffers.hpp"
#include "gpu/vk/image/transfer.hpp"

namespace lichii::gpu::vk {

class Target {
public:
    explicit Target(Device& device) : device_{device} {}
    Target(const Target&) = delete;
    Target& operator=(const Target&) = delete;
    ~Target();

    void Create(Buffers& buffers, const ImageView& image, VkImageUsageFlags usage);
    void Upload(Buffers& buffers, VkCommandBuffer commands);
    void Transition(VkCommandBuffer commands, VkImageLayout layout);
    void BeginColor(VkCommandBuffer commands, VkRect2D area, const std::array<f32, 4>* clear = nullptr);
    void Readback(VkCommandBuffer commands);
    void Readback(VkCommandBuffer commands, Rect region, BufferRange destination);
    void Commit(Buffers& buffers);

    VkImage Image() const { return image_; }
    VkImageSubresourceRange Range() const { return {copy_.imageSubresource.aspectMask, 0, 1, 0, 1}; }

private:
    Device& device_;
    BufferRange storage_{};
    std::optional<ImageTransfer> transfer_;
    VkBufferImageCopy copy_{};
    VkImage image_{};
    VkImageView view_{};
    VkImageLayout layout_{};
    VkDeviceMemory memory_{};
    VkBuffer staging_{};
    VkMappedMemoryRange mapped_{};
    std::span<std::byte> bytes_;
    std::optional<BufferRange> destination_;
    bool write_{};
};

} // namespace lichii::gpu::vk
