#include "gpu/vk/renderer/descriptors.hpp"

#include "gpu/vk/device/check.hpp"
#include "gpu/vk/pipeline/spans.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace lichii::gpu::vk {
namespace {

bool SamplesFloat(std::span<const u32> words) {
    if (words.size() < 5) {
        return false;
    }
    u32 scalar{};
    bool sampled{};
    for (words = words.subspan(5); !words.empty();) {
        const auto count = words.front() >> 16;
        const auto op = words.front() & 0xffff;
        if (!count || count > words.size()) {
            return false;
        }
        // SPIR-V OpTypeFloat (22) width and OpTypeImage (25) sampled type.
        if (op == 22 && count == 3 && words[2] == 32) {
            scalar = words[1];
        } else if (op == 25) {
            if (count < 9 || !scalar || words[2] != scalar) {
                return false;
            }
            sampled = true;
        }
        words = words.subspan(count);
    }
    return sampled;
}

VkFilter Filter(SamplerFilter filter) {
    switch (filter) {
    case SamplerFilter::Nearest:
        return VK_FILTER_NEAREST;
    case SamplerFilter::Linear:
        return VK_FILTER_LINEAR;
    }
    throw Error{"sampler filter", VK_ERROR_FEATURE_NOT_PRESENT};
}

VkSamplerAddressMode Address(SamplerAddress address) {
    switch (address) {
    case SamplerAddress::Repeat:
        return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    case SamplerAddress::MirroredRepeat:
        return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case SamplerAddress::ClampToEdge:
        return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    case SamplerAddress::ClampToBorder:
        return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    }
    throw Error{"sampler address", VK_ERROR_FEATURE_NOT_PRESENT};
}

VkBorderColor Border(const SamplerDescription& desc) {
    if ((desc.address_u != SamplerAddress::ClampToBorder && desc.address_v != SamplerAddress::ClampToBorder &&
         desc.address_w != SamplerAddress::ClampToBorder) ||
        desc.border_color == std::array<f32, 4>{}) {
        return VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    }
    if (desc.border_color == std::array{0.f, 0.f, 0.f, 1.f}) {
        return VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
    }
    if (desc.border_color == std::array{1.f, 1.f, 1.f, 1.f}) {
        return VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
    }
    return VK_BORDER_COLOR_FLOAT_CUSTOM_EXT;
}

VkSampler MakeSampler(Device& device, const SamplerDescription& desc, VkBorderColor border) {
    if (!std::isfinite(desc.lod_min) || !std::isfinite(desc.lod_max) || desc.lod_min > desc.lod_max ||
        !(std::abs(desc.lod_bias) <= device.Caps().properties.limits.maxSamplerLodBias)) {
        throw Error{"sampler LOD", VK_ERROR_FEATURE_NOT_PRESENT};
    }
    VkSamplerCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    info.minFilter = Filter(desc.min_filter);
    info.magFilter = Filter(desc.mag_filter);
    info.addressModeU = Address(desc.address_u);
    info.addressModeV = Address(desc.address_v);
    info.addressModeW = Address(desc.address_w);
    info.mipLodBias = desc.lod_bias;
    info.minLod = desc.lod_min;
    info.maxLod = desc.lod_max;
    switch (desc.mip_filter) {
    case SamplerMipFilter::None:
        // Vulkan VkSamplerCreateInfo: non-mipmapped filtering still distinguishes minification.
        info.minLod = 0;
        info.maxLod = 0.25f;
        break;
    case SamplerMipFilter::Nearest:
        break;
    case SamplerMipFilter::Linear:
        info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        break;
    default:
        throw Error{"sampler mip filter", VK_ERROR_FEATURE_NOT_PRESENT};
    }
    info.borderColor = border;
    VkSamplerCustomBorderColorCreateInfoEXT custom{};
    if (border == VK_BORDER_COLOR_FLOAT_CUSTOM_EXT) {
        if (!std::ranges::all_of(desc.border_color, [](f32 c) { return std::isfinite(c); })) {
            throw Error{"non-finite sampler border color", VK_ERROR_FEATURE_NOT_PRESENT};
        }
        custom.sType = VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT;
        custom.format = VK_FORMAT_R8G8B8A8_UNORM;
        std::ranges::copy(desc.border_color, custom.customBorderColor.float32);
        info.pNext = &custom;
    }
    return CreateHandle<VkSampler>("create sampler", device.Api().vkCreateSampler, device.Handle(), &info,
                                   nullptr);
}

std::span<const std::byte> UniformData(Buffers& buffers, const Binding& binding) {
    if (const auto* range = std::get_if<BufferRange>(&binding.resource)) {
        return buffers.View(*range);
    }
    if (const auto* data = std::get_if<std::span<const std::byte>>(&binding.resource)) {
        return *data;
    }
    return {};
}

} // namespace

bool DescriptorPlan::Add(const shader::Translated& stage, const VkPhysicalDeviceLimits& limits) {
    const auto& resources = stage.resources;
    u32 buffers{}, images{};
    for (const auto& resource : resources) {
        const std::pair location{resource.set, resource.binding};
        if (resource.set >= limits.maxBoundDescriptorSets || slots.contains(location)) {
            return false;
        }
        if (const auto* uniform = std::get_if<shader::UniformBuffer>(&resource.source)) {
            if (uniform->storage_descriptor || !uniform->bytes ||
                uniform->bytes > limits.maxUniformBufferRange) {
                return false;
            }
            const auto mask = limits.minUniformBufferOffsetAlignment - 1;
            bytes = (bytes + mask) & ~mask;
            slots.emplace(location, Uniform{bytes, uniform->bytes});
            bytes += uniform->bytes;
            ++buffers;
        } else if (const auto* texture = std::get_if<shader::Texture>(&resource.source)) {
            if (texture->dimension != 1 || texture->array || texture->shadow || texture->multisample ||
                texture->count != 1 || texture->stride ||
                !std::holds_alternative<std::monostate>(texture->sampler)) {
                return false;
            }
            slots.emplace(location, Texture{textures++});
            ++images;
        } else {
            return false;
        }
    }
    return (!images || SamplesFloat(stage.spirv)) && buffers <= limits.maxPerStageDescriptorUniformBuffers &&
           images <= limits.maxPerStageDescriptorSampledImages &&
           images <= limits.maxPerStageDescriptorSamplers &&
           resources.size() <= limits.maxPerStageResources &&
           slots.size() - textures <= limits.maxDescriptorSetUniformBuffers &&
           textures <= limits.maxDescriptorSetSampledImages && textures <= limits.maxDescriptorSetSamplers &&
           textures <= limits.maxSamplerAllocationCount;
}

Descriptors::~Descriptors() {
    device_.Api().vkDestroyDescriptorPool(device_.Handle(), pool_, nullptr);
    for (auto& sample : samples_) {
        device_.Api().vkDestroySampler(device_.Handle(), sample.sampler, nullptr);
    }
}

void Descriptors::Create(Pipeline pipeline) {
    layout_ = pipeline.layout;
    std::array<VkDescriptorPoolSize, 3> sizes{};
    VkDescriptorPoolCreateInfo pool{};
    pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pool.maxSets = static_cast<u32>(pipeline.sets.size());
    pool.pPoolSizes = sizes.data();
    if (pipeline.spans) {
        if (auto gate = pipeline.spans->sample_gate) {
            const auto slot = plan_.slots.find({gate->set, gate->binding});
            const auto* uniform =
                slot == plan_.slots.end() ? nullptr : std::get_if<DescriptorPlan::Uniform>(&slot->second);
            if (!uniform || gate->offset + sizeof(u32) > uniform->bytes) {
                throw Error{"conservative sample predicate", VK_ERROR_FEATURE_NOT_PRESENT};
            }
            sample_gate_ = uniform->offset + gate->offset;
        }
        status_.Create(sizeof(u32), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        sizes[pool.poolSizeCount++] = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
    }
    if (plan_.bytes) {
        uniforms_.Create(plan_.bytes, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        sizes[pool.poolSizeCount++] = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                       static_cast<u32>(plan_.slots.size()) - plan_.textures};
    }
    if (plan_.textures) {
        samples_.resize(plan_.textures);
        sizes[pool.poolSizeCount++] = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, plan_.textures};
    }
    pool_ = CreateHandle<VkDescriptorPool>("draw descriptor pool", device_.Api().vkCreateDescriptorPool,
                                           device_.Handle(), &pool, nullptr);
    sets_.resize(pool.maxSets);
    VkDescriptorSetAllocateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    info.descriptorPool = pool_;
    info.descriptorSetCount = pool.maxSets;
    info.pSetLayouts = pipeline.sets.data();
    Check(device_.Api().vkAllocateDescriptorSets(device_.Handle(), &info, sets_.data()),
          "draw descriptor sets");
    if (pipeline.spans) {
        const VkDescriptorBufferInfo buffer{status_.Handle(), 0, sizeof(u32)};
        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = sets_[pipeline::SpanPlan::kStatusSet];
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &buffer;
        device_.Api().vkUpdateDescriptorSets(device_.Handle(), 1, &write, 0, nullptr);
    }
    for (const auto& [location, slot] : plan_.slots) {
        if (const auto* uniform = std::get_if<DescriptorPlan::Uniform>(&slot)) {
            const VkDescriptorBufferInfo buffer{uniforms_.Handle(), uniform->offset, uniform->bytes};
            VkWriteDescriptorSet write{};
            write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            write.dstSet = sets_[location.first];
            write.dstBinding = location.second;
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            write.pBufferInfo = &buffer;
            device_.Api().vkUpdateDescriptorSets(device_.Handle(), 1, &write, 0, nullptr);
        } else {
            auto& sample = samples_[std::get<DescriptorPlan::Texture>(slot).index];
            sample.set = sets_[location.first];
            sample.binding = location.second;
        }
    }
}

void Descriptors::SetSampler(Sample& sample, const SamplerDescription& description) {
    if (sample.description != description) {
        if (sample.sampler) {
            device_.Api().vkDestroySampler(device_.Handle(), std::exchange(sample.sampler, VK_NULL_HANDLE),
                                           nullptr);
        }
        sample.description = description;
        sample.dirty = true;
    }
}

void Descriptors::Upload(Buffers& buffers, VkCommandBuffer commands, Sample& sample, const ImageView& image) {
    if (sample.source != image) {
        sample.target = std::make_unique<Target>(device_);
        sample.target->Create(buffers, image, VK_IMAGE_USAGE_SAMPLED_BIT);
        sample.source = image;
        sample.target->Upload(buffers, commands);
        sample.target->Transition(commands, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        sample.dirty = true;
    } else if (buffers.View(image.storage).empty()) {
        throw Error{"stale sampled image", VK_ERROR_UNKNOWN};
    }
}

void Descriptors::Bind(Buffers& buffers, VkCommandBuffer commands, std::span<const Binding> bindings,
                       Target& null_sample) {
    const auto& api = device_.Api();
    for (const auto& [location, slot] : plan_.slots) {
        const auto found = std::ranges::find_if(bindings, [&](const Binding& binding) {
            return location == std::pair{binding.set, binding.binding} && !binding.element;
        });
        if (found == bindings.end()) {
            throw Error{"missing graphics descriptor", VK_ERROR_FEATURE_NOT_PRESENT};
        }
        if (const auto* uniform = std::get_if<DescriptorPlan::Uniform>(&slot)) {
            const auto data = UniformData(buffers, *found);
            if (data.size() < uniform->bytes) {
                throw Error{"missing or short uniform data", VK_ERROR_FEATURE_NOT_PRESENT};
            }
            std::ranges::copy(data.first(uniform->bytes), uniforms_.Bytes().data() + uniform->offset);
        } else {
            auto& sample = samples_[std::get<DescriptorPlan::Texture>(slot).index];
            VkImageView view;
            if (const auto* sampled = std::get_if<SampledImage>(&found->resource)) {
                if (!sampled->description || sampled->image.format != Format::Rgba8Unorm) {
                    throw Error{"sampled RGBA8 image with sampler state", VK_ERROR_FEATURE_NOT_PRESENT};
                }
                SetSampler(sample, *sampled->description);
                Upload(buffers, commands, sample, sampled->image);
                view = sample.target->View();
            } else if (const auto* empty = std::get_if<NullSampledImage>(&found->resource)) {
                SetSampler(sample, empty->description);
                if (!null_sample.View()) {
                    null_sample.CreateNullSample(commands);
                }
                view = null_sample.View();
            } else {
                throw Error{"missing sampled image", VK_ERROR_FEATURE_NOT_PRESENT};
            }
            if (sample.view != view) {
                sample.view = view;
                sample.dirty = true;
            }
        }
    }
    const auto custom = std::ranges::count_if(samples_, [](const Sample& sample) {
        return Border(*sample.description) == VK_BORDER_COLOR_FLOAT_CUSTOM_EXT;
    });
    if (custom > device_.Caps().max_custom_border_color_samplers) {
        throw Error{"custom sampler border color limit", VK_ERROR_FEATURE_NOT_PRESENT};
    }
    for (auto& sample : samples_) {
        if (!sample.dirty) {
            continue;
        }
        if (!sample.sampler) {
            sample.sampler = MakeSampler(device_, *sample.description, Border(*sample.description));
        }
        const VkDescriptorImageInfo image{sample.sampler, sample.view,
                                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = sample.set;
        write.dstBinding = sample.binding;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = &image;
        api.vkUpdateDescriptorSets(device_.Handle(), 1, &write, 0, nullptr);
        sample.dirty = false;
    }
    if (sample_gate_) {
        u32 value{};
        std::memcpy(&value, uniforms_.Bytes().data() + *sample_gate_, sizeof(value));
        if (!value) {
            throw Error{"conservative implicit-LOD sampling", VK_ERROR_FEATURE_NOT_PRESENT};
        }
    }
    if (plan_.bytes) {
        uniforms_.Flush();
    }
    if (status_.Handle()) {
        std::memset(status_.Bytes().data(), 0, sizeof(u32));
        status_.Flush();
    }
    api.vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0,
                                static_cast<u32>(sets_.size()), sets_.data(), 0, nullptr);
}

void Descriptors::FinishSpans(VkCommandBuffer commands) {
    VkMemoryBarrier2 barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_GEOMETRY_SHADER_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo dep{};
    dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &barrier;
    device_.Api().vkCmdPipelineBarrier2(commands, &dep);
    pending_spans_ = true;
}

void Descriptors::CheckSpans() {
    if (pending_spans_) {
        pending_spans_ = false;
        status_.Invalidate();
        u32 status{};
        std::memcpy(&status, status_.Bytes().data(), sizeof(status));
        if (status) {
            throw Error{"unsupported conservative primitive", VK_ERROR_FEATURE_NOT_PRESENT};
        }
    }
}

} // namespace lichii::gpu::vk
