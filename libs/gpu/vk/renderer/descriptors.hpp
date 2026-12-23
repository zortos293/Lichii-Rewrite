#pragma once

#include "gpu/vk/pipeline/pipeline.hpp"
#include "gpu/vk/renderer/target.hpp"

namespace lichii::gpu::vk {

struct DescriptorPlan {
    struct Uniform {
        u64 offset;
        u32 bytes;
    };
    struct Texture {
        u32 index;
    };
    std::map<std::pair<u32, u32>, std::variant<Uniform, Texture>> slots;
    u64 bytes{};
    u32 textures{};

    bool Add(const shader::Translated& stage, const VkPhysicalDeviceLimits& limits);
};

class Descriptors {
public:
    Descriptors(Device& device, const DescriptorPlan& plan) : device_{device}, plan_{plan} {}
    ~Descriptors();
    Descriptors(const Descriptors&) = delete;
    Descriptors& operator=(const Descriptors&) = delete;

    void Create(Pipeline pipeline);
    void Bind(Buffers& buffers, VkCommandBuffer commands, std::span<const Binding> bindings,
              Target& null_sample);
    void FinishSpans(VkCommandBuffer commands);
    void CheckSpans();
    bool Matches(Pipeline pipeline, const DescriptorPlan& plan) const {
        return layout_ == pipeline.layout && &plan_ == &plan;
    }

private:
    struct Sample {
        std::optional<SamplerDescription> description;
        VkSampler sampler{};
        std::optional<ImageView> source;
        std::unique_ptr<Target> target;
        VkImageView view{};
        VkDescriptorSet set{};
        u32 binding{};
        bool dirty{};
    };

    void SetSampler(Sample& sample, const SamplerDescription& description);
    void Upload(Buffers& buffers, VkCommandBuffer commands, Sample& sample, const ImageView& image);
    Device& device_;
    const DescriptorPlan& plan_;
    VkPipelineLayout layout_{};
    VkDescriptorPool pool_{};
    std::vector<VkDescriptorSet> sets_;
    HostBuffer uniforms_{device_};
    HostBuffer status_{device_};
    std::optional<u64> sample_gate_;
    bool pending_spans_{};
    std::vector<Sample> samples_;
};

} // namespace lichii::gpu::vk
