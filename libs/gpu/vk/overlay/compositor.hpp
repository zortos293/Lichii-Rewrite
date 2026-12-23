#pragma once

#include "host/overlay/image.hpp"

#include <volk.h>

#include <expected>
#include <memory>
#include <span>

namespace lichii::gpu::vk {

class OverlayCompositor {
public:
    static std::expected<std::unique_ptr<OverlayCompositor>, VkResult>
    Create(const VolkDeviceTable& api, VkDevice device, std::span<const std::uint32_t> shader,
           VkImageView overlay, VkImageView frame);

    ~OverlayCompositor();
    OverlayCompositor(const OverlayCompositor&) = delete;
    OverlayCompositor& operator=(const OverlayCompositor&) = delete;

    void Record(VkCommandBuffer commands, host::overlay::Extent extent) const;

private:
    OverlayCompositor(const VolkDeviceTable& table, VkDevice handle) : api{table}, device{handle} {}

    const VolkDeviceTable& api;
    VkDevice device;
    VkDescriptorSetLayout set_layout{};
    VkDescriptorPool pool{};
    VkDescriptorSet set{};
    VkPipelineLayout layout{};
    VkPipeline pipeline{};
};

} // namespace lichii::gpu::vk
