// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
#include "gpu/vk/renderer/target.hpp"

#include "gpu/vk/device/check.hpp"
#include "gpu/vk/image/format.hpp"

#include <algorithm>
#include <cstring>

namespace lichii::gpu::vk {
namespace {

VkDeviceMemory Allocate(Device& device, VkMemoryRequirements requirements, VkMemoryPropertyFlags flags) {
    VkPhysicalDeviceMemoryProperties properties{};
    device.Loader().vkGetPhysicalDeviceMemoryProperties(device.Physical(), &properties);
    for (u32 i = 0; i < properties.memoryTypeCount; ++i) {
        if ((requirements.memoryTypeBits & (1u << i)) &&
            (properties.memoryTypes[i].propertyFlags & flags) == flags) {
            VkMemoryAllocateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            info.allocationSize = requirements.size;
            info.memoryTypeIndex = i;
            return CreateHandle<VkDeviceMemory>("allocate target", device.Api().vkAllocateMemory,
                                                device.Handle(), &info, nullptr);
        }
    }
    throw Error{"target memory type", VK_ERROR_FEATURE_NOT_PRESENT};
}

} // namespace

HostBuffer::~HostBuffer() {
    const auto& api = device_.Api();
    const auto handle = device_.Handle();
    if (!bytes_.empty()) {
        api.vkUnmapMemory(handle, mapped_.memory);
    }
    api.vkDestroyBuffer(handle, buffer_, nullptr);
    api.vkFreeMemory(handle, mapped_.memory, nullptr);
}

void HostBuffer::Create(u64 size, VkBufferUsageFlags usage) {
    const auto& api = device_.Api();
    const auto handle = device_.Handle();
    VkBufferCreateInfo buffer{};
    buffer.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer.size = size;
    buffer.usage = usage;
    buffer_ = CreateHandle<VkBuffer>("create staging", api.vkCreateBuffer, handle, &buffer, nullptr);
    VkMemoryRequirements requirements{};
    api.vkGetBufferMemoryRequirements(handle, buffer_, &requirements);
    mapped_.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
    mapped_.memory = Allocate(device_, requirements, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    mapped_.size = VK_WHOLE_SIZE;
    Check(api.vkBindBufferMemory(handle, buffer_, mapped_.memory, 0), "bind staging");
    void* data{};
    Check(api.vkMapMemory(handle, mapped_.memory, 0, VK_WHOLE_SIZE, 0, &data), "map staging");
    bytes_ = {static_cast<std::byte*>(data), size};
}

void HostBuffer::Flush() const {
    Check(device_.Api().vkFlushMappedMemoryRanges(device_.Handle(), 1, &mapped_), "flush staging");
}

void HostBuffer::Invalidate() const {
    Check(device_.Api().vkInvalidateMappedMemoryRanges(device_.Handle(), 1, &mapped_), "read staging");
}

Target::~Target() {
    const auto& api = device_.Api();
    const auto handle = device_.Handle();
    api.vkDestroyImageView(handle, view_, nullptr);
    api.vkDestroyImage(handle, image_, nullptr);
    api.vkFreeMemory(handle, memory_, nullptr);
}

void Target::Create(Buffers& buffers, const ImageView& image, VkImageUsageFlags usage,
                    std::optional<std::array<f32, 2>> stencil_bounds) {
    const bool integer = image.format == Format::Rgba8Uint || image.format == Format::Rgba8Sint;
    const auto plan = ImageTransfer::Plan(image);
    const bool depth = image.format == Format::D32Float || image.format == Format::D24UnormS8Uint;
    if (!plan || (!integer && !depth && image.format != Format::Rgba8Unorm) || image.samples != 1 ||
        (!(usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) && image.extent.depth != 1) || image.base_layer ||
        image.layers != 1 || image.base_mip || image.levels != 1) {
        throw Error{"single-level target", VK_ERROR_FORMAT_NOT_SUPPORTED};
    }
    transfer_ = *plan;
    if (buffers.View(image.storage).empty()) {
        throw Error{"stale render target", VK_ERROR_UNKNOWN};
    }
    storage_ = *buffers.Resolve(image.storage.pool, image.storage.offset, plan->GuestBytes());
    stencil_bounds_ = stencil_bounds;
    CreateImage(image.format, image.extent,
                VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | usage);
    const auto mask_bytes = stencil_bounds ? plan->StagingBytes() / sizeof(f32) : 0;
    staging_.Create(plan->StagingBytes() + mask_bytes,
                    VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
}

void Target::CreateNullSample(VkCommandBuffer commands) {
    CreateImage(Format::Rgba8Unorm, {1, 1}, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    Transition(commands, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const VkClearColorValue zero{};
    const auto range = Range();
    device_.Api().vkCmdClearColorImage(commands, image_, layout_, &zero, 1, &range);
    Transition(commands, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

void Target::CreateImage(Format format, Extent extent, VkImageUsageFlags usage) {
    const auto& api = device_.Api();
    const auto handle = device_.Handle();
    VkImageCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.imageType = extent.depth > 1 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    info.format = HostFormat(stencil_bounds_ ? Format::D32FloatS8Uint : format);
    info.extent = {extent.width, extent.height, extent.depth};
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.usage = usage;
    VkImageFormatProperties properties{};
    Check(device_.Loader().vkGetPhysicalDeviceImageFormatProperties(
              device_.Physical(), info.format, info.imageType, info.tiling, info.usage, 0, &properties),
          "check target usage");
    if (info.extent.width > properties.maxExtent.width || info.extent.height > properties.maxExtent.height ||
        info.extent.depth > properties.maxExtent.depth) {
        throw Error{"target size", VK_ERROR_FORMAT_NOT_SUPPORTED};
    }
    image_ = CreateHandle<VkImage>("create target", api.vkCreateImage, handle, &info, nullptr);
    VkMemoryRequirements requirements{};
    api.vkGetImageMemoryRequirements(handle, image_, &requirements);
    memory_ = Allocate(device_, requirements, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    Check(api.vkBindImageMemory(handle, image_, memory_, 0), "bind target");
    const bool depth = format == Format::D32Float || format == Format::D24UnormS8Uint;
    copies_[0].imageSubresource = {depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copies_[0].imageExtent = info.extent;
    if (stencil_bounds_ || (transfer_ && transfer_->StencilOffset())) {
        copies_[1].bufferOffset = stencil_bounds_ ? transfer_->StagingBytes() : transfer_->StencilOffset();
        copies_[1].imageSubresource = {VK_IMAGE_ASPECT_STENCIL_BIT, 0, 0, 1};
        copies_[1].imageExtent = info.extent;
        copy_count_ = 2;
    }
    if (usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
                 VK_IMAGE_USAGE_SAMPLED_BIT)) {
        VkImageViewCreateInfo view{};
        view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        view.image = image_;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = info.format;
        view.subresourceRange = Range();
        view_ =
            CreateHandle<VkImageView>("create target view", api.vkCreateImageView, handle, &view, nullptr);
    }
}

void Target::Transition(VkCommandBuffer commands, VkImageLayout layout) {
    VkImageMemoryBarrier2 barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    barrier.srcStageMask = barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.oldLayout = layout_;
    barrier.newLayout = layout;
    barrier.image = image_;
    barrier.subresourceRange = Range();
    VkDependencyInfo dependency{};
    dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dependency.imageMemoryBarrierCount = 1;
    dependency.pImageMemoryBarriers = &barrier;
    VkMemoryBarrier2 staging{};
    if (layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) {
        staging.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
        staging.srcStageMask = staging.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        staging.srcAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
        staging.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        dependency.memoryBarrierCount = 1;
        dependency.pMemoryBarriers = &staging;
    }
    device_.Api().vkCmdPipelineBarrier2(commands, &dependency);
    layout_ = layout;
}

void Target::Upload(Buffers& buffers, VkCommandBuffer commands, Rect region,
                    std::optional<BufferRows> source) {
    if (!transfer_->Upload(buffers.View(storage_), staging_.Bytes())) {
        throw Error{"stage target", VK_ERROR_UNKNOWN};
    }
    if (source) {
        const auto input = buffers.View(source->buffer);
        const auto row = u64{region.width} * 4;
        const auto extent = copies_[0].imageExtent;
        const auto first_row = u64{source->z} * extent.height + u64(region.y);
        for (u32 y = 0; y < region.height; ++y) {
            const auto offset = ((first_row + y) * extent.width + u64(region.x)) * 4;
            std::ranges::copy(input.subspan(y * source->pitch, row), staging_.Bytes().data() + offset);
        }
    }
    if (stencil_bounds_) {
        const auto [low, high] = *stencil_bounds_;
        const auto bytes = staging_.Bytes();
        const auto mask = bytes.subspan(transfer_->StagingBytes());
        for (std::size_t i = 0; i < mask.size(); ++i) {
            f32 stored;
            std::memcpy(&stored, bytes.data() + i * sizeof(stored), sizeof(stored));
            mask[i] = std::byte{low <= stored && stored <= high};
        }
    }
    CopyToImage(commands);
}

void Target::UploadFramebuffer(VkCommandBuffer commands, const ImageView& image,
                               std::span<const std::byte> bytes) {
    const auto plan = ImageTransfer::Plan(image);
    if (!plan || plan->GuestBytes() != bytes.size()) {
        throw Error{"block-linear framebuffer", VK_ERROR_FORMAT_NOT_SUPPORTED};
    }
    CreateImage(image.format, image.extent,
                VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    staging_.Create(plan->StagingBytes(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    if (!plan->Upload(bytes, staging_.Bytes())) {
        throw Error{"stage framebuffer", VK_ERROR_UNKNOWN};
    }
    CopyToImage(commands);
}

void Target::CopyToImage(VkCommandBuffer commands) {
    staging_.Flush();
    Transition(commands, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    device_.Api().vkCmdCopyBufferToImage(commands, staging_.Handle(), image_, layout_, copy_count_,
                                         copies_.data());
}

VkRenderingAttachmentInfo Target::Attachment(VkCommandBuffer commands, VkImageLayout layout) {
    Transition(commands, layout);
    VkRenderingAttachmentInfo attachment{};
    attachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    attachment.imageView = view_;
    attachment.imageLayout = layout_;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    return attachment;
}

void Target::BeginColor(VkCommandBuffer commands, VkRect2D area, const VkClearColorValue* clear,
                        Target* depth) {
    auto color = Attachment(commands, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    if (clear) {
        color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        color.clearValue.color = *clear;
    }
    VkRenderingInfo rendering{};
    rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    rendering.renderArea = area;
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &color;
    VkRenderingAttachmentInfo depth_info{};
    if (depth) {
        depth_info = depth->Attachment(commands, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
        rendering.pDepthAttachment = &depth_info;
        if (depth->Range().aspectMask & VK_IMAGE_ASPECT_STENCIL_BIT) {
            rendering.pStencilAttachment = &depth_info;
        }
    }
    device_.Api().vkCmdBeginRendering(commands, &rendering);
}

void Target::Blit(VkCommandBuffer commands, Target& source, Rect from, Rect to, bool mirror_x,
                  bool mirror_y) {
    VkFormatProperties properties{};
    device_.Loader().vkGetPhysicalDeviceFormatProperties(device_.Physical(), VK_FORMAT_R8G8B8A8_UNORM,
                                                         &properties);
    constexpr auto required = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
    if ((properties.optimalTilingFeatures & required) != required) {
        throw Error{"RGBA8 image blit", VK_ERROR_FORMAT_NOT_SUPPORTED};
    }
    source.Transition(commands, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    Transition(commands, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit blit{};
    blit.srcSubresource = blit.dstSubresource = copies_[0].imageSubresource;
    blit.srcOffsets[0] = {from.x, from.y, 0};
    blit.srcOffsets[1] = {from.x + static_cast<i32>(from.width), from.y + static_cast<i32>(from.height), 1};
    if (mirror_x) {
        std::swap(blit.srcOffsets[0].x, blit.srcOffsets[1].x);
    }
    if (mirror_y) {
        std::swap(blit.srcOffsets[0].y, blit.srcOffsets[1].y);
    }
    blit.dstOffsets[0] = {to.x, to.y, 0};
    blit.dstOffsets[1] = {to.x + static_cast<i32>(to.width), to.y + static_cast<i32>(to.height), 1};
    device_.Api().vkCmdBlitImage(commands, source.image_, source.layout_, image_, layout_, 1, &blit,
                                 VK_FILTER_NEAREST);
}

void Target::Readback(VkCommandBuffer commands, Rect region, BufferRows destination) {
    copies_[0].imageOffset = {region.x, region.y, static_cast<i32>(destination.z)};
    copies_[0].imageExtent = {region.width, region.height, 1};
    destination_ = destination;
    Readback(commands);
}

void Target::Readback(VkCommandBuffer commands, u8 color_mask) {
    Transition(commands, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    device_.Api().vkCmdCopyImageToBuffer(commands, image_, layout_, staging_.Handle(), copy_count_,
                                         copies_.data());
    VkMemoryBarrier2 barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo dependency{};
    dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &barrier;
    device_.Api().vkCmdPipelineBarrier2(commands, &dependency);
    write_mask_ = color_mask;
}

void Target::Commit(Buffers& buffers) {
    if (!write_mask_) {
        return;
    }
    staging_.Invalidate();
    const auto bytes = staging_.Bytes();
    if (destination_) {
        const auto& [buffer, pitch, mirror_y, z] = *destination_;
        const auto row = u64{copies_[0].imageExtent.width} * 4;
        const auto height = copies_[0].imageExtent.height;
        if (!mirror_y && pitch == row) {
            if (!buffers.Write(buffer, bytes.first(buffer.size))) {
                throw Error{"land texture copy", VK_ERROR_UNKNOWN};
            }
            return;
        }
        if (buffers.View(buffer).empty()) {
            throw Error{"stale texture copy", VK_ERROR_UNKNOWN};
        }
        for (u32 y = 0; y < height; ++y) {
            const auto source = mirror_y ? height - 1 - y : y;
            const auto range = buffers.Resolve(buffer.pool, buffer.offset + y * pitch, row);
            if (!range || !buffers.Write(*range, bytes.subspan(source * row, row))) {
                throw Error{"land texture copy", VK_ERROR_UNKNOWN};
            }
        }
        return;
    }
    const auto original = buffers.View(storage_);
    if (write_mask_ != 0xf) {
        std::vector<std::byte> previous(bytes.size());
        if (!transfer_->Upload(original, previous)) {
            throw Error{"read masked target", VK_ERROR_UNKNOWN};
        }
        for (u32 channel = 0; channel < 4; ++channel) {
            if (!(write_mask_ & (1u << channel))) {
                for (u64 i = channel; i < bytes.size(); i += 4) {
                    bytes[i] = previous[i];
                }
            }
        }
    }
    std::vector<std::byte> output(original.begin(), original.end());
    if (!transfer_->Download(bytes, output) || !buffers.Write(storage_, output)) {
        throw Error{"land render target", VK_ERROR_UNKNOWN};
    }
}

} // namespace lichii::gpu::vk
