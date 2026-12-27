#include "gpu/vk/device/device.hpp"

#include <catch2/catch_test_macros.hpp>

namespace lichii::gpu::vk {

TEST_CASE("Surface-free devices have a graphics queue but cannot present") {
    auto device = Device::OpenHeadless();
    REQUIRE(device);
    CHECK((*device)->Caps().MeetsFloor());
    CHECK((*device)->GraphicsQueue() != VK_NULL_HANDLE);
    auto result = (*device)->PresentClear({640, 480}, {});
    REQUIRE_FALSE(result);
    CHECK(result.error().operation == "presentation requires a surface");
    CHECK_FALSE((*device)->PresentImage({}, {}));
}

TEST_CASE("Fragment helper queries use the enabled Vulkan 1.3 feature") {
    const auto opened = Device::OpenHeadless();
    REQUIRE(opened);
    const auto& device = **opened;
    VkPhysicalDeviceVulkan13Features supported{};
    supported.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    VkPhysicalDeviceFeatures2 features{};
    features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    features.pNext = &supported;
    device.Loader().vkGetPhysicalDeviceFeatures2(device.Physical(), &features);
    Capabilities available{};
    available.v13 = supported;
    available.Apply(device.Policy());
    CHECK(device.Caps().v13.shaderDemoteToHelperInvocation == available.v13.shaderDemoteToHelperInvocation);
}

TEST_CASE("Lavapipe creates a sampler with a typed custom border") {
    const auto opened = Device::OpenHeadless();
    REQUIRE(opened);
    const auto& device = **opened;
    const auto& caps = device.Caps();
    REQUIRE(caps.max_custom_border_color_samplers > 0);
    REQUIRE(caps.custom_border_colors.customBorderColors);
    CHECK_FALSE(caps.custom_border_colors.customBorderColorWithoutFormat);
    CHECK(caps.v13.pNext == nullptr);
    VkPhysicalDeviceCustomBorderColorPropertiesEXT limits{};
    limits.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_PROPERTIES_EXT;
    VkPhysicalDeviceProperties2 properties{};
    properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    properties.pNext = &limits;
    device.Loader().vkGetPhysicalDeviceProperties2(device.Physical(), &properties);
    CHECK(caps.max_custom_border_color_samplers == limits.maxCustomBorderColorSamplers);

    VkSamplerCustomBorderColorCreateInfoEXT border{};
    border.sType = VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT;
    border.customBorderColor = {.float32 = {0, 1, 0, 1}};
    border.format = VK_FORMAT_R8G8B8A8_UNORM;
    VkSamplerCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    info.pNext = &border;
    info.addressModeU = info.addressModeV = info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    info.borderColor = VK_BORDER_COLOR_FLOAT_CUSTOM_EXT;
    VkSampler sampler{};
    REQUIRE(device.Api().vkCreateSampler(device.Handle(), &info, nullptr, &sampler) == VK_SUCCESS);
    device.Api().vkDestroySampler(device.Handle(), sampler, nullptr);
}

TEST_CASE("Lavapipe exposes vertex feedback without requiring a surface") {
    const auto opened = Device::OpenHeadless();
    REQUIRE(opened);
    const auto& device = **opened;
    CHECK(device.Caps().ShaderCaps(VK_SHADER_STAGE_VERTEX_BIT).max_feedback_stride >= 36);
    CHECK(device.Caps().feedback.maxTransformFeedbackBufferSize >= 1024);
    CHECK(device.Api().vkCmdBindTransformFeedbackBuffersEXT != nullptr);
    CHECK(device.Api().vkCmdBeginTransformFeedbackEXT != nullptr);
    CHECK(device.Api().vkCmdEndTransformFeedbackEXT != nullptr);
    CHECK(device.Caps().v13.pNext == nullptr);
}

} // namespace lichii::gpu::vk
