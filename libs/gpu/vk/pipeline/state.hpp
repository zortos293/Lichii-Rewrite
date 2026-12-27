#pragma once

#include "gpu/vk/pipeline/pipeline.hpp"

#include <compare>

namespace lichii::gpu::vk::pipeline {

struct Stream {
    u32 binding, stride;
    VkVertexInputRate rate;
    auto operator<=>(const Stream&) const = default;
};

struct Input {
    u32 location, binding;
    VkFormat format;
    u32 offset;
    auto operator<=>(const Input&) const = default;
};

struct Equation {
    VkBlendFactor src, dst;
    VkBlendOp op;
    auto operator<=>(const Equation&) const = default;
};

struct Target {
    VkFormat format;
    bool blend;
    Equation color, alpha;
    u32 mask;
    auto operator<=>(const Target&) const = default;
};

struct Face {
    VkStencilOp fail, pass, depth_fail;
    VkCompareOp compare;
    u32 compare_mask, write_mask, reference;
    auto operator<=>(const Face&) const = default;
};

struct SpanGrid {
    u32 scale_x, scale_y, quarters, width, height, provoking;
    auto operator<=>(const SpanGrid&) const = default;
};

struct State {
    VkPrimitiveTopology topology{};
    u32 patch_control_points{};
    bool restart{};
    std::vector<Stream> streams;
    std::vector<Input> inputs;
    std::vector<Target> colors;
    VkFormat depth{}, stencil{};
    VkSampleCountFlagBits samples{VK_SAMPLE_COUNT_1_BIT};
    u32 sample_mask{};
    bool alpha_to_coverage{};
    Compare alpha_test{Compare::Always};
    VkPolygonMode polygon{};
    VkCullModeFlags cull{};
    VkFrontFace front{};
    bool discard{}, clamp{};
    bool provoking_last{};
    float line_width{}, bias{}, bias_clamp{}, slope{};
    std::optional<VkCompareOp> depth_test;
    bool depth_write{};
    std::optional<std::array<float, 2>> bounds;
    std::optional<std::array<Face, 2>> faces;
    std::optional<SpanGrid> spans;
    auto operator<=>(const State&) const = default;
};

inline constexpr u32 kAlphaReferenceOffset = 24;
inline constexpr u32 kAlphaSpecId = 0;

bool ProvokingLast(const Capabilities& caps, const DrawState& draw, Topology topology);
State Describe(const Capabilities& caps, const DrawState& draw, Topology topology);
bool HasMain(std::span<const u32> words, VkShaderStageFlagBits stage, const Capabilities& caps);
void CheckAlphaTest(std::span<const u32> words, u32 push_bytes);
void CheckVertexInputs(std::span<const u32> words, std::span<const Input> inputs);
void CheckFormats(const Device& device, const State& state);
VkPipeline CreateGraphics(const Device& device, VkPipelineCache cache, VkPipelineLayout layout,
                          const State& state, std::span<const VkPipelineShaderStageCreateInfo> stages,
                          const VkPipelineCreationFeedbackCreateInfo& feedback);

} // namespace lichii::gpu::vk::pipeline
