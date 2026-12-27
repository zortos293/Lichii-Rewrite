#include "gpu/vk/device/capabilities.hpp"

#include <algorithm>

namespace lichii::gpu::vk {

bool Capabilities::MeetsFloor() const {
    return properties.apiVersion >= VK_API_VERSION_1_3 && v12.timelineSemaphore && v12.bufferDeviceAddress &&
           v13.dynamicRendering && v13.synchronization2;
}

u32 Capabilities::FeedbackStride() const {
    if (!feedback.maxTransformFeedbackBuffers || !feedback.maxTransformFeedbackStreams) {
        return 0;
    }
    const auto limit = std::min<u64>(
        {feedback.maxTransformFeedbackBufferDataStride, feedback.maxTransformFeedbackBufferDataSize,
         feedback.maxTransformFeedbackStreamDataSize, feedback.maxTransformFeedbackBufferSize});
    return static_cast<u32>(limit) & ~3u;
}

void Capabilities::Apply(const Quirks& quirks) {
    if (quirks.Applies(VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME) ||
        quirks.Applies("VK_EXT_transform_feedback.transformFeedback") ||
        quirks.Applies("transformFeedback")) {
        feedback = {};
    }
    if (quirks.Applies(VK_EXT_PROVOKING_VERTEX_EXTENSION_NAME) ||
        quirks.Applies("VK_EXT_provoking_vertex.provokingVertexLast") ||
        quirks.Applies("provokingVertexLast")) {
        provoking.provokingVertexLast = VK_FALSE;
    }
    if (!provoking.provokingVertexLast || !FeedbackStride() ||
        quirks.Applies("VK_EXT_provoking_vertex.transformFeedbackPreservesProvokingVertex") ||
        quirks.Applies("transformFeedbackPreservesProvokingVertex")) {
        provoking.transformFeedbackPreservesProvokingVertex = VK_FALSE;
    }
    if (quirks.Applies(VK_KHR_INDEX_TYPE_UINT8_EXTENSION_NAME) ||
        quirks.Applies(VK_EXT_INDEX_TYPE_UINT8_EXTENSION_NAME) || quirks.Applies("indexTypeUint8") ||
        quirks.Applies("VK_KHR_index_type_uint8.indexTypeUint8") ||
        quirks.Applies("VK_EXT_index_type_uint8.indexTypeUint8")) {
        index_type_uint8 = nullptr;
    }
    custom_border_colors.customBorderColorWithoutFormat = VK_FALSE;
    if (!custom_border_colors.customBorderColors || !max_custom_border_color_samplers ||
        quirks.Applies(VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME) ||
        quirks.Applies("VK_EXT_custom_border_color.customBorderColors")) {
        custom_border_colors.customBorderColors = VK_FALSE;
        max_custom_border_color_samplers = 0;
    }
    if (quirks.Applies("shaderFloat16")) {
        v12.shaderFloat16 = VK_FALSE;
    }
    if (quirks.Applies("shaderDemoteToHelperInvocation") ||
        quirks.Applies(VK_EXT_SHADER_DEMOTE_TO_HELPER_INVOCATION_EXTENSION_NAME)) {
        v13.shaderDemoteToHelperInvocation = VK_FALSE;
    }
    if (quirks.Applies("shaderDenormFlushToZeroFloat32")) {
        driver.shaderDenormFlushToZeroFloat32 = VK_FALSE;
    }
    if (quirks.Applies("shaderDenormPreserveFloat16")) {
        driver.shaderDenormPreserveFloat16 = VK_FALSE;
    }
    if (quirks.Applies("VK_SHADER_STAGE_GEOMETRY_BIT")) {
        subgroup.subgroupSupportedStages &= ~VkShaderStageFlags{VK_SHADER_STAGE_GEOMETRY_BIT};
    }
    if (quirks.Applies("OpGroupNonUniformShuffle")) {
        subgroup.subgroupSupportedOperations &= ~VkSubgroupFeatureFlags{VK_SUBGROUP_FEATURE_SHUFFLE_BIT};
    }
}

shader::HostCaps Capabilities::ShaderCaps(VkShaderStageFlagBits stage) const {
    shader::HostCaps caps;
    if (stage == VK_SHADER_STAGE_VERTEX_BIT) {
        caps.max_feedback_stride = FeedbackStride();
    }
    if (subgroup.subgroupSupportedStages & stage) {
        const auto ops = subgroup.subgroupSupportedOperations;
        constexpr VkSubgroupFeatureFlags warp = VK_SUBGROUP_FEATURE_BALLOT_BIT |
                                                VK_SUBGROUP_FEATURE_SHUFFLE_BIT |
                                                VK_SUBGROUP_FEATURE_ARITHMETIC_BIT;
        if (subgroup.subgroupSize == 32 && (ops & warp) == warp) {
            caps.lanes = shader::Lanes::Warp32;
        } else if (subgroup.subgroupSize >= 4 && (ops & VK_SUBGROUP_FEATURE_SHUFFLE_BIT)) {
            caps.lanes = shader::Lanes::Quad;
        }
        caps.quad = (ops & VK_SUBGROUP_FEATURE_QUAD_BIT) &&
                    (stage == VK_SHADER_STAGE_FRAGMENT_BIT || stage == VK_SHADER_STAGE_COMPUTE_BIT ||
                     subgroup.subgroupQuadOperationsInAllStages);
    }
    if (driver.shaderDenormFlushToZeroFloat32 &&
        driver.denormBehaviorIndependence != VK_SHADER_FLOAT_CONTROLS_INDEPENDENCE_NONE) {
        caps.flush = shader::FlushMode::ExecutionMode;
    }
    caps.preserve_float32 = driver.shaderSignedZeroInfNanPreserveFloat32;
    caps.preserve_float64 = features.shaderFloat64 && driver.shaderSignedZeroInfNanPreserveFloat64;
    caps.float16 = v12.shaderFloat16 && driver.shaderDenormPreserveFloat16 &&
                   driver.shaderSignedZeroInfNanPreserveFloat16 && driver.shaderRoundingModeRTEFloat16;
    caps.float64 = features.shaderFloat64;
    caps.draw_parameters = v11.shaderDrawParameters;
    caps.output_layer = v12.shaderOutputLayer;
    caps.geometry = features.geometryShader;
    caps.tessellation = features.tessellationShader;
    caps.storage_read_without_format = features.shaderStorageImageReadWithoutFormat;
    caps.storage_write_without_format = features.shaderStorageImageWriteWithoutFormat;
    caps.uniform_buffers =
        std::min(caps.uniform_buffers, properties.limits.maxPerStageDescriptorUniformBuffers);
    return caps;
}

std::optional<Queues> SelectQueues(std::span<const VkQueueFamilyProperties> families,
                                   std::span<const VkBool32> present) {
    std::optional<u32> graphics, display;
    constexpr VkQueueFlags required = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
    for (u32 i = 0; i < families.size(); ++i) {
        if ((families[i].queueFlags & required) == required) {
            if (present[i]) {
                return Queues{i, i};
            }
            graphics = i;
        }
        if (present[i]) {
            display = i;
        }
    }
    if (graphics && display) {
        return Queues{*graphics, *display};
    }
    return std::nullopt;
}

int Preference(VkPhysicalDeviceType type) {
    switch (type) {
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
        return 4;
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
        return 3;
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
        return 2;
    case VK_PHYSICAL_DEVICE_TYPE_CPU:
        return 0;
    default:
        return 1;
    }
}

} // namespace lichii::gpu::vk
