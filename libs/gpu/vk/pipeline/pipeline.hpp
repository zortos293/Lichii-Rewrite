#pragma once

#include "gpu/draw_state/draw_state.hpp"
#include "gpu/vk/device/device.hpp"

namespace lichii::gpu::vk {

class PipelineShader;
namespace pipeline {
struct SpanPlan;
}

struct Pipeline {
    VkPipeline handle;
    VkPipelineLayout layout;
    std::span<const VkDescriptorSetLayout> sets;
    VkShaderStageFlags stages{};
    const pipeline::SpanPlan* spans{};
};

struct PipelineStats {
    u64 shader_modules{};
    u64 pipeline_calls{};
    u64 lookups_reused{};
    u64 pending_joins{};
    u64 valid_feedback{};
    u64 driver_cache_hits{};
};

class Pipelines {
public:
    static std::expected<std::unique_ptr<Pipelines>, Error> Open(const Device& device,
                                                                 std::span<const std::byte> initial = {});
    ~Pipelines();
    Pipelines(const Pipelines&) = delete;
    Pipelines& operator=(const Pipelines&) = delete;

    [[nodiscard]] std::optional<shader::HostCaps> ShaderCaps(shader::Stage stage) const;
    [[nodiscard]] std::expected<const PipelineShader*, Error>
    Import(shader::Stage stage, const shader::HostCaps& caps, const shader::Translated& translated);

    [[nodiscard]] std::expected<Pipeline, Error> Graphics(const PipelineShader& vertex,
                                                          const PipelineShader& fragment,
                                                          const DrawState& state, Topology topology,
                                                          const PipelineShader* evaluation = nullptr);
    [[nodiscard]] std::expected<Pipeline, Error> Compute(const PipelineShader& compute,
                                                         const Bindings& bindings);
    [[nodiscard]] PipelineStats Stats() const;
    [[nodiscard]] std::expected<std::vector<std::byte>, Error> Snapshot() const;

private:
    struct Cache;
    explicit Pipelines(const Device& device);
    std::unique_ptr<Cache> cache;
};

} // namespace lichii::gpu::vk
