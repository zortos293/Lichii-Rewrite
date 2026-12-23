#include "gpu/vk/pipeline/state.hpp"

#include "gpu/vk/device/check.hpp"
#include "gpu/vk/image/format.hpp"
#include "gpu/vk/pipeline/spans.hpp"

#include <algorithm>
#include <cmath>

namespace lichii::gpu::vk::pipeline {
namespace {

[[noreturn]] void Unsupported(std::string_view what) {
    throw Error{what, VK_ERROR_FEATURE_NOT_PRESENT};
}

VkPrimitiveTopology Primitive(Topology topology) {
    switch (topology) {
    case Topology::Points:
        return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case Topology::Lines:
        return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case Topology::LineStrip:
        return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case Topology::Triangles:
        return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    case Topology::TriangleStrip:
        return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    case Topology::TriangleFan:
        return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
    case Topology::Patches:
        return VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
    default:
        Unsupported("primitive topology");
    }
}

bool SupportedSize(float size, VkBool32 enabled, const float (&range)[2]) {
    return size == 1 || (enabled && std::isfinite(size) && size > 0 && size >= range[0] && size <= range[1]);
}

Equation Blend(BlendEquation eq) {
    if (eq.source >= BlendFactor::Src1Color || eq.destination >= BlendFactor::Src1Color) {
        Unsupported("dual source blending");
    }
    return {static_cast<VkBlendFactor>(eq.source), static_cast<VkBlendFactor>(eq.destination),
            static_cast<VkBlendOp>(eq.op)};
}

Face Stencil(const StencilFace& face) {
    return {static_cast<VkStencilOp>(face.fail),
            static_cast<VkStencilOp>(face.pass),
            static_cast<VkStencilOp>(face.depth_fail),
            static_cast<VkCompareOp>(face.compare),
            face.compare_mask,
            face.write_mask,
            face.reference};
}

VkStencilOpState Native(Face face) {
    return {face.fail,         face.pass,       face.depth_fail, face.compare,
            face.compare_mask, face.write_mask, face.reference};
}

void CheckFormat(const Device& device, VkFormat format, VkFormatFeatureFlags usage,
                 VkSampleCountFlagBits samples) {
    VkFormatProperties props{};
    device.Loader().vkGetPhysicalDeviceFormatProperties(device.Physical(), format, &props);
    const auto available =
        usage == VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT ? props.bufferFeatures : props.optimalTilingFeatures;
    if ((available & usage) != usage) {
        throw Error{"pipeline format features", VK_ERROR_FORMAT_NOT_SUPPORTED};
    }
    if (usage != VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) {
        VkImageFormatProperties image{};
        const auto attachment = usage & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT
                                    ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT
                                    : VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        Check(
            device.Loader().vkGetPhysicalDeviceImageFormatProperties(
                device.Physical(), format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, attachment, 0, &image),
            "attachment format");
        if (!(image.sampleCounts & samples)) {
            throw Error{"attachment format sample count", VK_ERROR_FORMAT_NOT_SUPPORTED};
        }
    }
}

void VertexInput(State& state, const DrawState& draw, const VkPhysicalDeviceLimits& limits) {
    for (const auto& stream : draw.streams) {
        if (stream.slot >= limits.maxVertexInputBindings ||
            stream.stride > limits.maxVertexInputBindingStride || stream.instance_divisor.value_or(1) != 1 ||
            std::ranges::contains(state.streams, stream.slot, &Stream::binding)) {
            Unsupported("vertex binding or divisor");
        }
        state.streams.push_back(
            {stream.slot, stream.stride,
             stream.instance_divisor ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX});
    }
    for (const auto& attr : draw.attributes) {
        const auto format = HostFormat(attr.format);
        if (format == VK_FORMAT_UNDEFINED || attr.location >= limits.maxVertexInputAttributes ||
            attr.offset > limits.maxVertexInputAttributeOffset ||
            !std::ranges::contains(state.streams, attr.stream, &Stream::binding) ||
            std::ranges::contains(state.inputs, attr.location, &Input::location)) {
            Unsupported("vertex attribute");
        }
        state.inputs.push_back({attr.location, attr.stream, format, attr.offset});
    }
    std::ranges::sort(state.streams);
    std::ranges::sort(state.inputs);
}

void Attachments(State& state, const DrawState& draw, const Capabilities& caps) {
    const auto& limits = caps.properties.limits;
    if (draw.colors.size() > limits.maxColorAttachments) {
        Unsupported("color attachment count");
    }
    std::optional<u32> samples;
    const auto check_samples = [&](u32 count, VkSampleCountFlags allowed) {
        if ((count != 1 && count != 2 && count != 4 && count != 8) || !(allowed & count) ||
            samples.value_or(count) != count) {
            Unsupported("attachment sample count");
        }
        samples = count;
        state.samples = static_cast<VkSampleCountFlagBits>(count);
    };
    for (const auto& slot : draw.colors) {
        Target target{};
        if (slot) {
            check_samples(slot->image.samples, limits.framebufferColorSampleCounts);
            target.format = HostFormat(slot->image.format);
            if (target.format == VK_FORMAT_UNDEFINED || slot->write_mask > 15) {
                Unsupported("color attachment");
            }
            target.mask = slot->write_mask;
            target.blend = slot->blend;
            if (slot->blend) {
                target.color = Blend(slot->color);
                target.alpha = Blend(slot->alpha);
            }
        }
        if (!state.colors.empty() && !caps.features.independentBlend) {
            auto first = state.colors.front();
            first.format = target.format;
            if (first != target) {
                Unsupported("independent blend");
            }
        }
        state.colors.push_back(target);
    }
    if (draw.depth) {
        check_samples(draw.depth->samples, limits.framebufferDepthSampleCounts);
        state.depth = HostFormat(draw.depth->format);
        if (state.depth == VK_FORMAT_UNDEFINED) {
            Unsupported("depth attachment");
        }
        if (state.depth == VK_FORMAT_D24_UNORM_S8_UINT || state.depth == VK_FORMAT_D32_SFLOAT_S8_UINT) {
            check_samples(draw.depth->samples, limits.framebufferStencilSampleCounts);
            state.stencil = state.depth;
        }
    }
    const auto& ds = draw.depth_stencil;
    if ((ds.depth_test || ds.depth_write || ds.depth_bounds) && !draw.depth) {
        Unsupported("missing depth attachment");
    }
    if (ds.depth_test || ds.depth_write) {
        state.depth_test = static_cast<VkCompareOp>(ds.depth_test.value_or(Compare::Always));
    }
    state.depth_write = ds.depth_write;
    if (ds.depth_bounds) {
        const auto [low, high] = *ds.depth_bounds;
        if (!caps.features.depthBounds || !(0 <= low && low <= high && high <= 1)) {
            Unsupported("depth bounds");
        }
        state.bounds = ds.depth_bounds;
    }
    if (ds.stencil_test) {
        if (!state.stencil) {
            Unsupported("missing stencil attachment");
        }
        state.faces = std::array{Stencil(ds.front), Stencil(ds.back)};
    }
}

} // namespace

bool ProvokingLast(const Capabilities& caps, const DrawState& draw, Topology topology) {
    if (draw.raster.provoking_vertex == ProvokingVertex::First) {
        return false;
    }
    const bool supported =
        caps.provoking.provokingVertexLast &&
        (!draw.feedback || (caps.provoking.transformFeedbackPreservesProvokingVertex &&
                            (topology != Topology::TriangleFan || caps.feedback_preserves_fan)));
    if (!supported && draw.raster.provoking_vertex == ProvokingVertex::Last) {
        Unsupported("last provoking vertex");
    }
    return supported;
}

State Describe(const Capabilities& caps, const DrawState& draw, Topology topology) {
    State state;
    state.topology = Primitive(topology);
    if (topology == Topology::Patches) {
        if (!caps.features.tessellationShader || !draw.patch_control_points ||
            draw.patch_control_points > std::min(32u, caps.properties.limits.maxTessellationPatchSize) ||
            draw.feedback || (draw.indices && draw.indices->restart)) {
            Unsupported("tessellation patch state");
        }
        state.patch_control_points = draw.patch_control_points;
    }
    if (draw.alpha_test > Compare::Always) {
        Unsupported("alpha test");
    }
    state.alpha_test = draw.raster.discard ? Compare::Always : draw.alpha_test;
    if (draw.indices) {
        const auto type = draw.indices->type;
        if (type == IndexType::U8 && !caps.index_type_uint8) {
            Unsupported("8-bit indices");
        }
        if (draw.indices->restart) {
            const auto cut = type == IndexType::U8 ? 0xffu : type == IndexType::U16 ? 0xffffu : ~0u;
            if (*draw.indices->restart != cut || topology == Topology::Points ||
                topology == Topology::Lines || topology == Topology::Triangles) {
                Unsupported("primitive restart");
            }
            state.restart = true;
        }
    }
    state.provoking_last = ProvokingLast(caps, draw, topology);
    if (draw.raster.conservative) {
        state.spans = Grid(caps, draw, topology, state.provoking_last);
    } else if (draw.raster.subpixel_bias != SubpixelBias{} ||
               draw.raster.dilation > Dilation::ThreeQuarterPixel) {
        Unsupported("subpixel precision or dilation");
    }
    VertexInput(state, draw, caps.properties.limits);
    Attachments(state, draw, caps);
    const auto& raster = draw.raster;
    const auto& limits = caps.properties.limits;
    const bool points = topology == Topology::Points;
    const bool lines = topology == Topology::Lines || topology == Topology::LineStrip;
    const bool polygons = !points && !lines;
    if (points && !SupportedSize(raster.point_size, caps.features.largePoints, limits.pointSizeRange)) {
        Unsupported("point size");
    }
    if (polygons && raster.polygon == PolygonMode::Point && raster.point_size != 1) {
        Unsupported("polygon point size");
    }
    state.line_width = lines || (polygons && raster.polygon == PolygonMode::Line) ? raster.line_width : 1;
    if (!SupportedSize(state.line_width, caps.features.wideLines, limits.lineWidthRange)) {
        Unsupported("line width");
    }
    if (draw.viewports.size() > 1 || (raster.depth_clamp && !caps.features.depthClamp) ||
        (raster.polygon != PolygonMode::Fill && !caps.features.fillModeNonSolid) ||
        (raster.bias_clamp != 0 && !caps.features.depthBiasClamp) || !std::isfinite(raster.depth_bias) ||
        !std::isfinite(raster.slope_factor) || !std::isfinite(raster.bias_clamp)) {
        Unsupported("raster state");
    }
    state.polygon = static_cast<VkPolygonMode>(raster.polygon);
    state.cull = static_cast<VkCullModeFlags>(raster.cull);
    state.front = raster.clockwise ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
    state.discard = raster.discard;
    state.clamp = raster.depth_clamp;
    state.bias = raster.depth_bias;
    state.bias_clamp = raster.bias_clamp;
    state.slope = raster.slope_factor;
    state.sample_mask = raster.sample_mask;
    state.alpha_to_coverage = raster.alpha_to_coverage;
    return state;
}

void CheckFormats(const Device& device, const State& state) {
    for (auto input : state.inputs) {
        CheckFormat(device, input.format, VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT, VK_SAMPLE_COUNT_1_BIT);
    }
    if (state.depth) {
        CheckFormat(device, state.depth, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT, state.samples);
    }
    for (const auto& slot : state.colors) {
        if (slot.format) {
            VkFormatFeatureFlags flags = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
            if (slot.blend) {
                flags |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT;
            }
            CheckFormat(device, slot.format, flags, state.samples);
        }
    }
}

VkPipeline CreateGraphics(const Device& device, VkPipelineCache cache, VkPipelineLayout layout,
                          const State& state, std::span<const VkPipelineShaderStageCreateInfo> stages,
                          const VkPipelineCreationFeedbackCreateInfo& feedback) {
    std::vector<VkVertexInputBindingDescription> streams;
    std::vector<VkVertexInputAttributeDescription> inputs;
    for (auto stream : state.streams) {
        streams.push_back({stream.binding, stream.stride, stream.rate});
    }
    for (auto input : state.inputs) {
        inputs.push_back({input.location, input.binding, input.format, input.offset});
    }
    VkPipelineVertexInputStateCreateInfo vertex{};
    vertex.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertex.vertexBindingDescriptionCount = static_cast<u32>(streams.size());
    vertex.pVertexBindingDescriptions = streams.data();
    vertex.vertexAttributeDescriptionCount = static_cast<u32>(inputs.size());
    vertex.pVertexAttributeDescriptions = inputs.data();
    VkPipelineInputAssemblyStateCreateInfo assembly{};
    assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    assembly.topology = state.topology;
    assembly.primitiveRestartEnable = state.restart;
    VkPipelineViewportStateCreateInfo viewport{};
    viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewport.viewportCount = viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{};
    raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    VkPipelineRasterizationProvokingVertexStateCreateInfoEXT provoking{};
    if (state.provoking_last) {
        provoking.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_PROVOKING_VERTEX_STATE_CREATE_INFO_EXT;
        provoking.provokingVertexMode = VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT;
        raster.pNext = &provoking;
    }
    raster.polygonMode = state.polygon;
    raster.cullMode = state.cull;
    raster.frontFace = state.front;
    raster.rasterizerDiscardEnable = state.discard;
    raster.depthClampEnable = state.clamp;
    raster.lineWidth = state.line_width;
    raster.depthBiasEnable = state.bias != 0 || state.slope != 0;
    raster.depthBiasConstantFactor = state.bias;
    raster.depthBiasClamp = state.bias_clamp;
    raster.depthBiasSlopeFactor = state.slope;
    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = state.samples;
    ms.pSampleMask = &state.sample_mask;
    ms.alphaToCoverageEnable = state.alpha_to_coverage;
    VkPipelineDepthStencilStateCreateInfo depth{};
    depth.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depth.depthTestEnable = state.depth_test.has_value();
    depth.depthWriteEnable = state.depth_write;
    depth.depthCompareOp = state.depth_test.value_or(VK_COMPARE_OP_ALWAYS);
    if (state.bounds) {
        depth.depthBoundsTestEnable = VK_TRUE;
        depth.minDepthBounds = state.bounds->front();
        depth.maxDepthBounds = state.bounds->back();
    }
    if (state.faces) {
        depth.stencilTestEnable = VK_TRUE;
        depth.front = Native(state.faces->front());
        depth.back = Native(state.faces->back());
    }
    std::vector<VkFormat> formats;
    std::vector<VkPipelineColorBlendAttachmentState> blends;
    for (const auto& slot : state.colors) {
        formats.push_back(slot.format);
        blends.push_back({slot.blend, slot.color.src, slot.color.dst, slot.color.op, slot.alpha.src,
                          slot.alpha.dst, slot.alpha.op, slot.mask});
    }
    VkPipelineColorBlendStateCreateInfo blend{};
    blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blend.attachmentCount = static_cast<u32>(blends.size());
    blend.pAttachments = blends.data();
    VkPipelineRenderingCreateInfo rendering{};
    rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    rendering.pNext = &feedback;
    rendering.colorAttachmentCount = blend.attachmentCount;
    rendering.pColorAttachmentFormats = formats.data();
    rendering.depthAttachmentFormat = state.depth;
    rendering.stencilAttachmentFormat = state.stencil;
    constexpr std::array states{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
                                VK_DYNAMIC_STATE_BLEND_CONSTANTS};
    VkPipelineDynamicStateCreateInfo dynamic{};
    dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamic.dynamicStateCount = states.size();
    dynamic.pDynamicStates = states.data();
    VkPipelineTessellationStateCreateInfo tessellation{};
    tessellation.sType = VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO;
    tessellation.patchControlPoints = state.patch_control_points;
    VkGraphicsPipelineCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info.pNext = &rendering;
    info.stageCount = static_cast<u32>(stages.size());
    info.pStages = stages.data();
    info.pVertexInputState = &vertex;
    info.pInputAssemblyState = &assembly;
    info.pTessellationState = state.patch_control_points ? &tessellation : nullptr;
    info.pRasterizationState = &raster;
    if (!state.discard) {
        info.pViewportState = &viewport;
        info.pMultisampleState = &ms;
        info.pDepthStencilState = &depth;
        info.pColorBlendState = &blend;
        info.pDynamicState = &dynamic;
    }
    info.layout = layout;
    return CreateHandle<VkPipeline>("graphics pipeline", device.Api().vkCreateGraphicsPipelines,
                                    device.Handle(), cache, 1u, &info, nullptr);
}

} // namespace lichii::gpu::vk::pipeline
