#include "gpu/vk/pipeline/spans.hpp"

#include <bit>
#include <utility>

namespace lichii::gpu::vk::pipeline {
namespace {

constexpr unsigned char kBytes[]{
#embed "conservative.spv"
};
constexpr auto kGeometry = std::bit_cast<std::array<u32, sizeof(kBytes) / sizeof(u32)>>(kBytes);

} // namespace

SpanGrid Grid(const Capabilities& caps, const DrawState& draw, Topology topology, bool last) {
    const auto& f = caps.features;
    const auto& limits = caps.properties.limits;
    const auto type = caps.properties.deviceType;
    const bool supported_gpu =
        (type == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU || type == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) &&
        limits.standardSampleLocations && f.occlusionQueryPrecise;
    if ((type != VK_PHYSICAL_DEVICE_TYPE_CPU && !supported_gpu) || !f.geometryShader || !f.shaderInt64 ||
        !f.vertexPipelineStoresAndAtomics || limits.subPixelPrecisionBits != 8 ||
        limits.maxGeometryShaderInvocations < 4 || limits.maxGeometryOutputVertices < 64 ||
        limits.maxGeometryInputComponents < 12 || limits.maxGeometryOutputComponents < 12 ||
        limits.maxGeometryTotalOutputComponents < 768 ||
        limits.maxBoundDescriptorSets <= SpanPlan::kStatusSet ||
        !limits.maxPerStageDescriptorStorageBuffers || !limits.maxPerStageResources ||
        limits.maxStorageBufferRange < sizeof(u32)) {
        throw Error{"conservative raster capabilities", VK_ERROR_FEATURE_NOT_PRESENT};
    }
    const auto& r = draw.raster;
    const auto& ds = draw.depth_stencil;
    if (topology != Topology::Triangles || draw.indices || draw.feedback || draw.depth || ds.depth_test ||
        ds.depth_write || ds.depth_bounds || ds.stencil_test || draw.alpha_test != Compare::Always ||
        r.polygon != PolygonMode::Fill || r.cull != Cull::None || r.depth_clamp || r.discard ||
        r.alpha_to_coverage || !(r.sample_mask & 1) || r.depth_bias != 0 || r.slope_factor != 0 ||
        r.bias_clamp != 0 || r.subpixel_bias.x > 8 || r.subpixel_bias.y > 8 ||
        r.dilation > Dilation::ThreeQuarterPixel || r.provoking_vertex > ProvokingVertex::PreferLast ||
        draw.viewports.size() != 1 || draw.colors.size() != 1 || !draw.colors[0] || draw.colors[0]->blend ||
        draw.colors[0]->write_mask != 15) {
        throw Error{"conservative raster state", VK_ERROR_FEATURE_NOT_PRESENT};
    }
    const auto& image = draw.colors[0]->image;
    const auto& v = draw.viewports.front();
    const auto [w, h, d] = image.extent;
    if (image.format != Format::Rgba8Unorm || image.samples != 1 || d != 1 || !std::has_single_bit(w) ||
        !std::has_single_bit(h) || w > 64 || h > 64 || v.x != 0 || v.y != f32(h) || v.width != f32(w) ||
        v.height != -f32(h) || v.min_depth != 0 || v.max_depth != 1 ||
        (v.scissor && (v.scissor->x || v.scissor->y || v.scissor->width != w || v.scissor->height != h))) {
        throw Error{"conservative raster grid", VK_ERROR_FEATURE_NOT_PRESENT};
    }
    return {256u << r.subpixel_bias.x,
            256u << r.subpixel_bias.y,
            std::to_underlying(r.dilation),
            w,
            h,
            last ? 2u : 0u};
}

std::vector<u32> SpanShader(const Device& device) {
    const auto& policy = device.Policy();
    if (policy.Applies("geometryShader") || policy.Applies("shaderInt64") ||
        policy.Applies("vertexPipelineStoresAndAtomics") || policy.Applies("occlusionQueryPrecise") ||
        policy.Applies("VK_EXT_conservative_rasterization")) {
        throw Error{"conservative raster policy", VK_ERROR_FEATURE_NOT_PRESENT};
    }
    return {kGeometry.begin(), kGeometry.end()};
}

VkPipeline CreateSpans(const Device& device, VkPipelineCache cache, VkPipelineLayout layout,
                       const State& state, VkPipelineShaderStageCreateInfo vertex,
                       VkPipelineShaderStageCreateInfo geometry, VkPipelineShaderStageCreateInfo fragment,
                       const VkPipelineCreationFeedbackCreateInfo& feedback) {
    const auto [sx, sy, q, w, h, p] = *state.spans;
    const std::array values{sx, sy, q, w, h, p};
    std::array<VkSpecializationMapEntry, values.size()> entries{};
    for (u32 i = 0; i < entries.size(); ++i) {
        entries[i] = {i, i * 4, sizeof(u32)};
    }
    const VkSpecializationInfo spec{static_cast<u32>(entries.size()), entries.data(), sizeof(values),
                                    values.data()};
    geometry.pSpecializationInfo = &spec;
    const std::array stages{vertex, geometry, fragment};
    return CreateGraphics(device, cache, layout, state, stages, feedback);
}

} // namespace lichii::gpu::vk::pipeline
