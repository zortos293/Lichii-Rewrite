#include "gpu/vk/device/device.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>

namespace lichii::gpu::vk {

TEST_CASE("Vulkan 1.3 alone does not imply the renderer floor") {
    Capabilities caps;
    caps.properties.apiVersion = VK_API_VERSION_1_3;
    caps.v12.timelineSemaphore = VK_TRUE;
    caps.v12.bufferDeviceAddress = VK_TRUE;
    caps.v13.synchronization2 = VK_TRUE;
    caps.v13.dynamicRendering = VK_TRUE;
    REQUIRE(caps.MeetsFloor());
    for (auto* required : {&caps.v12.timelineSemaphore, &caps.v12.bufferDeviceAddress,
                           &caps.v13.synchronization2, &caps.v13.dynamicRendering}) {
        *required = VK_FALSE;
        CHECK_FALSE(caps.MeetsFloor());
        *required = VK_TRUE;
    }
    caps.properties.apiVersion = VK_API_VERSION_1_2;
    CHECK_FALSE(caps.MeetsFloor());
    CHECK(Preference(VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) >
          Preference(VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU));
    CHECK(Preference(VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) > Preference(VK_PHYSICAL_DEVICE_TYPE_CPU));
    CHECK_FALSE(Device::Open({}).has_value());
}

TEST_CASE("Prefer a unified queue, accept split presentation, reject missing compute or WSI") {
    std::array<VkQueueFamilyProperties, 3> families{};
    std::array<VkBool32, 3> support{};
    families[0].queueFlags = VK_QUEUE_GRAPHICS_BIT;
    support[1] = VK_TRUE;
    CHECK_FALSE(SelectQueues(families, support));
    families[0].queueFlags |= VK_QUEUE_COMPUTE_BIT;
    auto split = SelectQueues(families, support);
    REQUIRE(split);
    CHECK(split->graphics == 0);
    CHECK(split->present == 1);
    families[2] = families[0];
    support[2] = VK_TRUE;
    auto combined = SelectQueues(families, support);
    REQUIRE(combined);
    CHECK(combined->graphics == 2);
    CHECK(combined->present == 2);
    support.fill(VK_FALSE);
    CHECK_FALSE(SelectQueues(families, support));
}

TEST_CASE("Shader specialization respects stage, subgroup width, format support and bans") {
    Capabilities caps;
    caps.properties.limits.maxPerStageDescriptorUniformBuffers = 16;
    caps.subgroup.subgroupSupportedStages = VK_SHADER_STAGE_COMPUTE_BIT;
    caps.subgroup.subgroupSupportedOperations =
        VK_SUBGROUP_FEATURE_BALLOT_BIT | VK_SUBGROUP_FEATURE_SHUFFLE_BIT | VK_SUBGROUP_FEATURE_ARITHMETIC_BIT;
    caps.subgroup.subgroupSize = 8;
    caps.v12.shaderFloat16 = VK_TRUE;
    caps.driver.shaderDenormPreserveFloat16 = VK_TRUE;
    caps.driver.shaderSignedZeroInfNanPreserveFloat16 = VK_TRUE;
    caps.driver.shaderRoundingModeRTEFloat16 = VK_TRUE;
    caps.features.shaderStorageImageWriteWithoutFormat = VK_TRUE;
    const auto compute = caps.ShaderCaps(VK_SHADER_STAGE_COMPUTE_BIT);
    CHECK(compute.uniform_buffers == 16);
    CHECK(compute.float16);
    CHECK_FALSE(compute.storage_read_without_format);
    CHECK(compute.storage_write_without_format);
    CHECK(compute.lanes == shader::Lanes::Quad);
    caps.subgroup.subgroupSize = 32;
    CHECK(caps.ShaderCaps(VK_SHADER_STAGE_COMPUTE_BIT).lanes == shader::Lanes::Warp32);
    CHECK(caps.ShaderCaps(VK_SHADER_STAGE_VERTEX_BIT).lanes == shader::Lanes::Scalar);
    caps.Apply(Quirks({VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS, 0, 0, "windows"}, {}));
    CHECK_FALSE(caps.ShaderCaps(VK_SHADER_STAGE_COMPUTE_BIT).float16);
}

TEST_CASE("Only usable typed custom borders count towards the sampler limit") {
    const Quirks warnings({VK_DRIVER_ID_MESA_TURNIP, 0, 0, "linux"}, {});
    REQUIRE(warnings.Applies(VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME, Action::Warn));
    Capabilities caps;
    caps.custom_border_colors.customBorderColorWithoutFormat = VK_TRUE;
    caps.max_custom_border_color_samplers = 64;
    SECTION("Formatless support cannot substitute for the base feature") {
        caps.Apply(warnings);
        CHECK(caps.max_custom_border_color_samplers == 0);
    }
    SECTION("An empty budget disables the feature") {
        caps.custom_border_colors.customBorderColors = VK_TRUE;
        caps.max_custom_border_color_samplers = 0;
        caps.Apply(warnings);
        CHECK_FALSE(caps.custom_border_colors.customBorderColors);
    }
    SECTION("Warnings do not ban advertised features") {
        caps.custom_border_colors.customBorderColors = VK_TRUE;
        caps.Apply(warnings);
        CHECK(caps.max_custom_border_color_samplers == 64);
        CHECK(caps.custom_border_colors.customBorderColors);
    }
    CHECK_FALSE(caps.custom_border_colors.customBorderColorWithoutFormat);
}

TEST_CASE("Provoking vertex order for capture needs both enabled features") {
    Capabilities caps;
    caps.provoking.provokingVertexLast = VK_TRUE;
    caps.provoking.transformFeedbackPreservesProvokingVertex = VK_TRUE;
    auto& limits = caps.feedback;
    limits.maxTransformFeedbackBuffers = limits.maxTransformFeedbackStreams = 1;
    limits.maxTransformFeedbackBufferSize = limits.maxTransformFeedbackBufferDataStride = 16;
    limits.maxTransformFeedbackStreamDataSize = limits.maxTransformFeedbackBufferDataSize = 16;
    SECTION("No feedback support") {
        limits.maxTransformFeedbackStreams = 0;
        caps.Apply({});
        CHECK(caps.provoking.provokingVertexLast);
        CHECK_FALSE(caps.provoking.transformFeedbackPreservesProvokingVertex);
    }
    SECTION("No last vertex support") {
        caps.provoking.provokingVertexLast = VK_FALSE;
        caps.Apply({});
        CHECK(caps.FeedbackStride() == 16);
        CHECK_FALSE(caps.provoking.transformFeedbackPreservesProvokingVertex);
    }
    SECTION("Both features enabled") {
        caps.Apply({});
        CHECK(caps.provoking.transformFeedbackPreservesProvokingVertex);
    }
}

TEST_CASE("One feedback stream respects the smallest buffer, stream and stride limits") {
    Capabilities caps;
    auto& limits = caps.feedback;
    CHECK(caps.FeedbackStride() == 0);
    limits.maxTransformFeedbackBuffers = 1;
    limits.maxTransformFeedbackStreams = 1;
    limits.maxTransformFeedbackBufferSize = 4096;
    limits.maxTransformFeedbackStreamDataSize = 512;
    limits.maxTransformFeedbackBufferDataSize = 512;
    limits.maxTransformFeedbackBufferDataStride = 512;
    SECTION("stream") {
        limits.maxTransformFeedbackStreamDataSize = 36;
    }
    SECTION("buffer") {
        limits.maxTransformFeedbackBufferDataSize = 36;
    }
    SECTION("stride") {
        limits.maxTransformFeedbackBufferDataStride = 36;
    }
    SECTION("storage") {
        limits.maxTransformFeedbackBufferSize = 39;
    }
    CHECK(caps.ShaderCaps(VK_SHADER_STAGE_VERTEX_BIT).max_feedback_stride == 36);
    CHECK(caps.ShaderCaps(VK_SHADER_STAGE_FRAGMENT_BIT).max_feedback_stride == 0);
    CHECK(caps.ShaderCaps(VK_SHADER_STAGE_COMPUTE_BIT).max_feedback_stride == 0);
    limits.maxTransformFeedbackStreams = 0;
    CHECK(caps.FeedbackStride() == 0);
}

} // namespace lichii::gpu::vk
