#pragma once

#include "gpu/shader/translator.hpp"
#include "gpu/vk/device/quirks.hpp"

#include <optional>

namespace lichii::gpu::vk {

struct Capabilities {
    VkPhysicalDeviceProperties properties{};
    VkPhysicalDeviceVulkan11Properties subgroup{};
    VkPhysicalDeviceVulkan12Properties driver{};
    VkPhysicalDeviceFeatures features{};
    VkPhysicalDeviceVulkan11Features v11{};
    VkPhysicalDeviceVulkan12Features v12{};
    VkPhysicalDeviceVulkan13Features v13{};
    const char* index_type_uint8{};
    VkPhysicalDeviceCustomBorderColorFeaturesEXT custom_border_colors{};
    u32 max_custom_border_color_samplers{};
    VkPhysicalDeviceTransformFeedbackPropertiesEXT feedback{};
    VkPhysicalDeviceProvokingVertexFeaturesEXT provoking{};
    bool feedback_preserves_fan{};

    bool MeetsFloor() const;
    u32 FeedbackStride() const;
    void Apply(const Quirks& quirks);
    shader::HostCaps ShaderCaps(VkShaderStageFlagBits stage) const;
};

struct Queues {
    u32 graphics;
    u32 present;
};

std::optional<Queues> SelectQueues(std::span<const VkQueueFamilyProperties> families,
                                   std::span<const VkBool32> present);
int Preference(VkPhysicalDeviceType type);

} // namespace lichii::gpu::vk
