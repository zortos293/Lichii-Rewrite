#pragma once

#include "gpu/vk/pipeline/state.hpp"

namespace lichii::gpu::vk::pipeline {

struct SpanPlan {
    static constexpr u32 kStatusSet = 2;
    struct SampleGate {
        u32 set, binding, offset;
    };
    std::optional<SampleGate> sample_gate;
};

SpanGrid Grid(const Capabilities& caps, const DrawState& draw, Topology topology, bool last);
SpanPlan InspectSpans(std::span<const u32> vertex, std::span<const u32> fragment);
std::vector<u32> SpanShader(const Device& device);
VkPipeline CreateSpans(const Device& device, VkPipelineCache cache, VkPipelineLayout layout,
                       const State& state, VkPipelineShaderStageCreateInfo vertex,
                       VkPipelineShaderStageCreateInfo geometry, VkPipelineShaderStageCreateInfo fragment,
                       const VkPipelineCreationFeedbackCreateInfo& feedback);

} // namespace lichii::gpu::vk::pipeline
