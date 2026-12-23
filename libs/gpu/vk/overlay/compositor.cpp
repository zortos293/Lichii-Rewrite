#include "gpu/vk/overlay/compositor.hpp"

#include <array>

namespace lichii::gpu::vk {

OverlayCompositor::~OverlayCompositor() {
    api.vkDestroyPipeline(device, pipeline, nullptr);
    api.vkDestroyPipelineLayout(device, layout, nullptr);
    api.vkDestroyDescriptorPool(device, pool, nullptr);
    api.vkDestroyDescriptorSetLayout(device, set_layout, nullptr);
}

std::expected<std::unique_ptr<OverlayCompositor>, VkResult>
OverlayCompositor::Create(const VolkDeviceTable& api, VkDevice device, std::span<const std::uint32_t> shader,
                          VkImageView overlay, VkImageView frame) {
    auto pass = std::unique_ptr<OverlayCompositor>{new OverlayCompositor{api, device}};
    constexpr auto kStorage = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    constexpr std::array bindings{
        VkDescriptorSetLayoutBinding{0, kStorage, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        VkDescriptorSetLayoutBinding{1, kStorage, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    };
    VkDescriptorSetLayoutCreateInfo set_info{};
    set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    set_info.bindingCount = bindings.size();
    set_info.pBindings = bindings.data();
    if (auto rc = api.vkCreateDescriptorSetLayout(device, &set_info, nullptr, &pass->set_layout)) {
        return std::unexpected{rc};
    }
    constexpr VkDescriptorPoolSize size{kStorage, 2};
    VkDescriptorPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pool_info.maxSets = 1;
    pool_info.poolSizeCount = 1;
    pool_info.pPoolSizes = &size;
    if (auto rc = api.vkCreateDescriptorPool(device, &pool_info, nullptr, &pass->pool)) {
        return std::unexpected{rc};
    }
    VkDescriptorSetAllocateInfo allocate{};
    allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocate.descriptorPool = pass->pool;
    allocate.descriptorSetCount = 1;
    allocate.pSetLayouts = &pass->set_layout;
    if (auto rc = api.vkAllocateDescriptorSets(device, &allocate, &pass->set)) {
        return std::unexpected{rc};
    }
    const std::array images{
        VkDescriptorImageInfo{VK_NULL_HANDLE, overlay, VK_IMAGE_LAYOUT_GENERAL},
        VkDescriptorImageInfo{VK_NULL_HANDLE, frame, VK_IMAGE_LAYOUT_GENERAL},
    };
    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = pass->set;
    write.descriptorCount = images.size();
    write.descriptorType = kStorage;
    write.pImageInfo = images.data();
    api.vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    VkPipelineLayoutCreateInfo layout_info{};
    layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layout_info.setLayoutCount = 1;
    layout_info.pSetLayouts = &pass->set_layout;
    if (auto rc = api.vkCreatePipelineLayout(device, &layout_info, nullptr, &pass->layout)) {
        return std::unexpected{rc};
    }
    VkShaderModuleCreateInfo module_info{};
    module_info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    module_info.codeSize = shader.size_bytes();
    module_info.pCode = shader.data();
    VkShaderModule module{};
    if (auto rc = api.vkCreateShaderModule(device, &module_info, nullptr, &module)) {
        return std::unexpected{rc};
    }
    VkComputePipelineCreateInfo compute{};
    compute.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    compute.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    compute.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    compute.stage.module = module;
    compute.stage.pName = "main";
    compute.layout = pass->layout;
    auto rc = api.vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &compute, nullptr, &pass->pipeline);
    api.vkDestroyShaderModule(device, module, nullptr);
    if (rc != VK_SUCCESS) {
        return std::unexpected{rc};
    }
    return pass;
}

void OverlayCompositor::Record(VkCommandBuffer commands, host::overlay::Extent extent) const {
    api.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    api.vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
    api.vkCmdDispatch(commands, (extent.width + 7) / 8, (extent.height + 7) / 8, 1);
}

} // namespace lichii::gpu::vk
