#include "gpu/vk/renderer/renderer.hpp"

#include "gpu/vk/pipeline/state.hpp"
#include "gpu/vk/renderer/target.hpp"
#include "gpu/vk/renderer/vertex.hpp"

#include <algorithm>
#include <cmath>
#include <format>

namespace lichii::gpu::vk {
namespace {

bool WritesStencil(const StencilFace& face) {
    return face.write_mask && (face.fail != StencilOp::Keep || face.depth_fail != StencilOp::Keep ||
                               face.pass != StencilOp::Keep);
}

VkViewport Validate(const Viewport& v, const VkPhysicalDeviceLimits& limits) {
    const auto& bounds = limits.viewportBoundsRange;
    const auto end_y = static_cast<double>(v.y) + v.height;
    if (!(v.width > 0 && v.height != 0 && static_cast<double>(v.width) <= limits.maxViewportDimensions[0] &&
          std::abs(static_cast<double>(v.height)) <= limits.maxViewportDimensions[1] && v.x >= bounds[0] &&
          static_cast<double>(v.x) + v.width <= bounds[1] && v.y >= bounds[0] && v.y <= bounds[1] &&
          end_y >= bounds[0] && end_y <= bounds[1] && v.min_depth >= 0 && v.min_depth <= 1 &&
          v.max_depth >= 0 && v.max_depth <= 1)) {
        throw Error{"viewport bounds", VK_ERROR_FEATURE_NOT_PRESENT};
    }
    return {v.x, v.y, v.width, v.height, v.min_depth, v.max_depth};
}

std::optional<std::array<f32, 2>> UseStencilBounds(DrawState& pipeline) {
    auto& ds = pipeline.depth_stencil;
    const auto bounds = ds.depth_bounds;
    if (!bounds) {
        return {};
    }
    const auto [low, high] = *bounds;
    if (!pipeline.depth || pipeline.depth->format != Format::D32Float || pipeline.depth->samples != 1 ||
        ds.depth_write || ds.stencil_test || !(0 <= low && low <= high && high <= 1)) {
        throw Error{"depth bounds", VK_ERROR_FEATURE_NOT_PRESENT};
    }
    pipeline.depth->format = Format::D32FloatS8Uint;
    ds.depth_bounds.reset();
    ds.stencil_test = true;
    ds.front = ds.back = StencilFace{.compare = Compare::Equal, .reference = 1, .write_mask = 0};
    return bounds;
}

} // namespace

std::optional<shader::HostCaps> VulkanRenderer::ShaderCaps(shader::Stage stage) const {
    CheckOwner();
    return pipelines_->ShaderCaps(stage);
}

std::expected<void, std::string> VulkanRenderer::RegisterGraphics(Program program,
                                                                  const shader::Translated& vertex,
                                                                  const shader::Translated& fragment,
                                                                  u32 push_bytes) {
    return RegisterStages(program, vertex, nullptr, fragment, push_bytes);
}

std::expected<void, std::string> VulkanRenderer::RegisterPatches(Program program,
                                                                 const shader::Translated& vertex,
                                                                 const shader::Translated& evaluation,
                                                                 const shader::Translated& fragment,
                                                                 u32 push_bytes) {
    return RegisterStages(program, vertex, &evaluation, fragment, push_bytes);
}

std::expected<void, std::string> VulkanRenderer::RegisterStages(Program program,
                                                                const shader::Translated& vertex,
                                                                const shader::Translated* evaluation,
                                                                const shader::Translated& fragment,
                                                                u32 push_bytes) {
    CheckOwner();
    if (programs_.contains(program.key)) {
        return std::unexpected("program key already registered");
    }
    DescriptorPlan plan;
    const auto& limits = Caps().properties.limits;
    if (!plan.Add(vertex, limits) || !plan.Add(fragment, limits) ||
        (evaluation && !plan.Add(*evaluation, limits))) {
        return std::unexpected("unsupported graphics descriptor layout");
    }
    if (push_bytes > 128 || push_bytes % sizeof(u32)) {
        return std::unexpected("invalid graphics push constant range");
    }
    const auto feedback = FeedbackStride(vertex.spirv);
    const PipelineShader* tes{};
    if (evaluation) {
        const auto caps = ShaderCaps(shader::Stage::TessEvaluation);
        if (!caps || feedback || push_bytes < 80 || program.shaders.size() != 3) {
            return std::unexpected("unsupported tessellation program");
        }
        const auto imported = pipelines_->Import(shader::Stage::TessEvaluation, *caps, *evaluation);
        if (!imported) {
            return std::unexpected(
                std::format("evaluation: {} ({})", imported.error().operation, int(imported.error().result)));
        }
        tes = *imported;
    }
    const auto vs = pipelines_->Import(shader::Stage::Vertex, *ShaderCaps(shader::Stage::Vertex), vertex);
    if (!vs) {
        return std::unexpected(std::format("vertex: {} ({})", vs.error().operation, int(vs.error().result)));
    }
    const auto fs =
        pipelines_->Import(shader::Stage::Fragment, *ShaderCaps(shader::Stage::Fragment), fragment);
    if (!fs) {
        return std::unexpected(
            std::format("fragment: {} ({})", fs.error().operation, int(fs.error().result)));
    }
    programs_.emplace(program.key, Stages{*vs,
                                          *fs,
                                          push_bytes,
                                          {program.shaders.begin(), program.shaders.end()},
                                          std::move(plan),
                                          feedback,
                                          tes});
    return {};
}

std::expected<void, Error> VulkanRenderer::RegisterCompute(Program program, const shader::Translated& compute,
                                                           u32 push_bytes) {
    CheckOwner();
    if (programs_.contains(program.key) || !compute.resources.empty() || push_bytes > 128 ||
        push_bytes % sizeof(u32)) {
        return std::unexpected(Error{"new descriptor-free compute program", VK_ERROR_FEATURE_NOT_PRESENT});
    }
    const auto cs =
        pipelines_->Import(shader::Stage::Compute, Caps().ShaderCaps(VK_SHADER_STAGE_COMPUTE_BIT), compute);
    if (!cs) {
        return std::unexpected(cs.error());
    }
    programs_.emplace(program.key,
                      Stages{*cs, nullptr, push_bytes, {program.shaders.begin(), program.shaders.end()}});
    return {};
}

const VulkanRenderer::Stages& VulkanRenderer::Lookup(const Bindings& bindings, bool graphics) const {
    const auto it = programs_.find(bindings.program.key);
    if (it == programs_.end() || (it->second.fragment != nullptr) != graphics ||
        bindings.resources.size() != it->second.descriptors.slots.size() ||
        it->second.push_bytes != bindings.push_constants.size() ||
        !std::ranges::equal(it->second.hashes, bindings.program.shaders) ||
        std::ranges::any_of(it->second.hashes, [&](ShaderHash hash) { return rejected_.contains(hash); })) {
        throw Error{"program or bindings unavailable", VK_ERROR_FEATURE_NOT_PRESENT};
    }
    return it->second;
}

void VulkanRenderer::Bind(Pipeline pipeline, const Bindings& bindings, VkPipelineBindPoint point) {
    const auto& api = device_->Api();
    api.vkCmdBindPipeline(commands_, point, pipeline.handle);
    const auto push = bindings.push_constants;
    if (!push.empty()) {
        api.vkCmdPushConstants(commands_, pipeline.layout, pipeline.stages, 0, static_cast<u32>(push.size()),
                               push.data());
    }
}

void VulkanRenderer::Draw(const DrawState& state, const DrawCall& call) {
    Run([&] {
        const auto* args = std::get_if<Direct>(&call.arguments);
        const auto* indirect = std::get_if<Indirect>(&call.arguments);
        if (state.raster.conservative &&
            (!args || !args->count || args->count % 3 || args->instances != 1 || args->first_instance ||
             state.indices || call.topology != Topology::Triangles)) {
            throw Error{"conservative direct triangles", VK_ERROR_FEATURE_NOT_PRESENT};
        }
        if ((!args && !indirect) || (args && !state.indices && args->base_vertex) ||
            state.colors.size() != 1 || !state.colors[0] || state.viewports.size() != 1 ||
            state.colors[0]->image.format != Format::Rgba8Unorm) {
            throw Error{"single-color draw", VK_ERROR_FEATURE_NOT_PRESENT};
        }
        const auto& image = state.colors[0]->image;
        if (state.depth) {
            const auto& a = image.storage;
            const auto& b = state.depth->storage;
            if ((state.depth->format != Format::D32Float && state.depth->format != Format::D24UnormS8Uint) ||
                state.depth->extent != image.extent ||
                (a.pool == b.pool && a.offset < b.offset + b.size && b.offset < a.offset + a.size)) {
                throw Error{"matching non-overlapping depth target", VK_ERROR_FEATURE_NOT_PRESENT};
            }
        }
        const auto& limits = Caps().properties.limits;
        const auto& [width, height, depth] = image.extent;
        const auto viewport = Validate(state.viewports[0], limits);
        const auto clip = state.viewports[0].scissor.value_or(Rect{0, 0, width, height});
        if (width > limits.maxFramebufferWidth || height > limits.maxFramebufferHeight || clip.x < 0 ||
            clip.y < 0 || u64(clip.x) + clip.width > width || u64(clip.y) + clip.height > height) {
            throw Error{"render area or scissor", VK_ERROR_FEATURE_NOT_PRESENT};
        }
        const auto& stages = Lookup(state.bindings, true);
        if (stages.evaluation && indirect) {
            throw Error{"indirect patches", VK_ERROR_FEATURE_NOT_PRESENT};
        }
        if (state.feedback && (!stages.feedback_stride || indirect)) {
            throw Error{"transform feedback", VK_ERROR_FEATURE_NOT_PRESENT};
        }
        auto topology = call.topology;
        auto pipeline_state = state;
        const auto stencil_bounds =
            Caps().features.depthBounds ? std::nullopt : UseStencilBounds(pipeline_state);
        if (indirect && (topology == Topology::Quads || topology == Topology::TriangleStrip)) {
            if (pipeline_state.indices) {
                pipeline_state.indices->restart.reset();
            }
            if (topology == Topology::Quads) {
                topology = Topology::Triangles;
            }
        }
        const auto pipeline = pipelines_->Graphics(*stages.first, *stages.fragment, pipeline_state, topology,
                                                   stages.evaluation);
        if (!pipeline) {
            throw pipeline.error();
        }
        BeginTarget(image, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
        if (state.feedback) {
            feedback_.emplace(*device_, *buffers_, state, stages.feedback_stride);
        }
        if (args) {
            BindVertexStreams(*device_, *buffers_, commands_, state, *args);
        }
        if (pipeline->spans || !stages.descriptors.slots.empty()) {
            if (!descriptors_ || !descriptors_->Matches(*pipeline, stages.descriptors)) {
                descriptors_ = std::make_unique<Descriptors>(*device_, stages.descriptors);
                descriptors_->Create(*pipeline);
            }
            descriptors_->Bind(*buffers_, commands_, state.bindings.resources, null_sample_);
        }
        if (state.depth) {
            depth_target_ = std::make_unique<Target>(*device_);
            depth_target_->Create(*buffers_, *state.depth, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                                  stencil_bounds);
            depth_target_->Upload(*buffers_, commands_);
        }
        target_->Upload(*buffers_, commands_);
        const auto& api = device_->Api();
        if (occlusion_) {
            api.vkCmdResetQueryPool(commands_, occlusion_, 0, 1);
        }
        target_->BeginColor(commands_, {{0, 0}, {width, height}}, nullptr, depth_target_.get());
        if (occlusion_) {
            api.vkCmdBeginQuery(commands_, occlusion_, 0, VK_QUERY_CONTROL_PRECISE_BIT);
        }
        Bind(*pipeline, state.bindings, VK_PIPELINE_BIND_POINT_GRAPHICS);
        if (!state.raster.discard) {
            if (state.alpha_test != Compare::Always) {
                api.vkCmdPushConstants(commands_, pipeline->layout, pipeline->stages,
                                       pipeline::kAlphaReferenceOffset, sizeof(f32), &state.alpha_reference);
            }
            const VkRect2D scissor{{clip.x, clip.y}, {clip.width, clip.height}};
            api.vkCmdSetViewport(commands_, 0, 1, &viewport);
            api.vkCmdSetScissor(commands_, 0, 1, &scissor);
            api.vkCmdSetBlendConstants(commands_, state.blend_constant.data());
        }
        if (feedback_) {
            feedback_->Begin(commands_);
        }
        if (indirect) {
            DrawIndirect(state, call.topology, *indirect);
        } else if (state.indices) {
            api.vkCmdDrawIndexed(commands_, args->count, args->instances, args->first, args->base_vertex,
                                 args->first_instance);
        } else {
            api.vkCmdDraw(commands_, args->count, args->instances, args->first, args->first_instance);
        }
        if (feedback_) {
            feedback_->End(commands_);
        }
        if (occlusion_) {
            api.vkCmdEndQuery(commands_, occlusion_, 0);
            sample_queue_ = state.submission.queue;
        }
        api.vkCmdEndRendering(commands_);
        if (pipeline->spans) {
            descriptors_->FinishSpans(commands_);
        }
        if (feedback_) {
            feedback_->Readback(commands_);
        }
        target_->Readback(commands_);
        const auto& ds = state.depth_stencil;
        if (depth_target_ &&
            (ds.depth_write || (ds.stencil_test && (WritesStencil(ds.front) || WritesStencil(ds.back))))) {
            depth_target_->Readback(commands_);
        }
        Send(commands_);
    });
}

void VulkanRenderer::Dispatch(const DispatchState& state) {
    Run([&] {
        const auto* groups = std::get_if<Workgroups>(&state.groups);
        const auto& max = Caps().properties.limits.maxComputeWorkGroupCount;
        if (!groups || groups->x > max[0] || groups->y > max[1] || groups->z > max[2]) {
            throw Error{"direct dispatch groups", VK_ERROR_FEATURE_NOT_PRESENT};
        }
        const auto& stages = Lookup(state.bindings, false);
        const auto pipeline = pipelines_->Compute(*stages.first, state.bindings);
        if (!pipeline) {
            throw pipeline.error();
        }
        Drain();
        Begin();
        Bind(*pipeline, state.bindings, VK_PIPELINE_BIND_POINT_COMPUTE);
        device_->Api().vkCmdDispatch(commands_, groups->x, groups->y, groups->z);
        Send(commands_);
    });
}

} // namespace lichii::gpu::vk
