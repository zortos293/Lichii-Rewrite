#include "gpu/vk/device/check.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <limits>

namespace lichii::gpu::vk {

std::optional<VkSurfaceFormatKHR> SurfaceFormat(const VolkInstanceTable& loader, VkPhysicalDevice physical,
                                                VkSurfaceKHR surface) {
    const auto formats =
        Enumerate<VkSurfaceFormatKHR>("surface formats", [&](u32* count, VkSurfaceFormatKHR* data) {
            return loader.vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, count, data);
        });
    for (auto format : {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB,
                        VK_FORMAT_R8G8B8A8_SRGB}) {
        for (const auto& offered : formats) {
            if (offered.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR &&
                (offered.format == format || offered.format == VK_FORMAT_UNDEFINED)) {
                return VkSurfaceFormatKHR{format, offered.colorSpace};
            }
        }
    }
    return std::nullopt;
}

void Device::ReleaseSwapchain() {
    for (auto semaphore : ready) {
        api.vkDestroySemaphore(device, semaphore, nullptr);
    }
    ready.clear();
    images.clear();
    if (chain) {
        api.vkDestroySwapchainKHR(device, chain, nullptr);
        chain = {};
    }
    extent = {};
    requested = {};
}

bool Device::Rebuild(VkExtent2D pixels) {
    if (chain) {
        Check(api.vkDeviceWaitIdle(device), "retire swapchain");
        ReleaseSwapchain();
    }
    VkSurfaceCapabilitiesKHR support{};
    Check(loader.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, surface, &support),
          "surface capabilities");
    extent = support.currentExtent;
    if (extent.width == std::numeric_limits<u32>::max()) {
        extent = {std::clamp(pixels.width, support.minImageExtent.width, support.maxImageExtent.width),
                  std::clamp(pixels.height, support.minImageExtent.height, support.maxImageExtent.height)};
    }
    if (!extent.width || !extent.height) {
        return false;
    }
    const auto format = SurfaceFormat(loader, physical, surface);
    if (!format || !(support.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
        throw Error{"swapchain format or usage", VK_ERROR_FORMAT_NOT_SUPPORTED};
    }
    auto count = support.minImageCount + 1;
    if (support.maxImageCount) {
        count = std::min(count, support.maxImageCount);
    }
    const std::array indices{families.graphics, families.present};
    const bool separate = families.graphics != families.present;
    VkSwapchainCreateInfoKHR info{};
    info.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    info.surface = surface;
    info.minImageCount = count;
    info.imageFormat = format->format;
    format_ = info.imageFormat;
    info.imageColorSpace = format->colorSpace;
    info.imageExtent = extent;
    info.imageArrayLayers = 1;
    info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    info.imageSharingMode = separate ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE;
    info.queueFamilyIndexCount = separate ? 2u : 0u;
    info.pQueueFamilyIndices = indices.data();
    info.preTransform = support.currentTransform;
    info.compositeAlpha =
        static_cast<VkCompositeAlphaFlagBitsKHR>(1u << std::countr_zero(support.supportedCompositeAlpha));
    info.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    info.clipped = VK_TRUE;
    chain =
        CreateHandle<VkSwapchainKHR>("create swapchain", api.vkCreateSwapchainKHR, device, &info, nullptr);
    images = Enumerate<VkImage>("swapchain images", [&](u32* size, VkImage* data) {
        return api.vkGetSwapchainImagesKHR(device, chain, size, data);
    });
    // A submission fence does not cover presentation. Reacquiring the image covers its last present wait.
    ready.resize(images.size());
    VkSemaphoreCreateInfo semaphore{};
    semaphore.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    for (auto& signal : ready) {
        signal = CreateHandle<VkSemaphore>("present semaphore", api.vkCreateSemaphore, device, &semaphore,
                                           nullptr);
    }
    requested = pixels;
    return true;
}

void Device::Record(VkImage image, const Source& source) {
    Check(api.vkResetCommandPool(device, pool, 0), "reset commands");
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    Check(api.vkBeginCommandBuffer(commands, &begin), "begin commands");
    VkImageMemoryBarrier2 barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo dependency{};
    dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dependency.imageMemoryBarrierCount = 1;
    dependency.pImageMemoryBarriers = &barrier;
    api.vkCmdPipelineBarrier2(commands, &dependency);
    if (const auto* color = std::get_if<VkClearColorValue>(&source)) {
        api.vkCmdClearColorImage(commands, image, barrier.newLayout, color, 1, &barrier.subresourceRange);
    } else {
        const auto& [input, crop] = std::get<PresentImageSource>(source);
        VkImageBlit blit{};
        blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.dstSubresource = blit.srcSubresource;
        blit.srcOffsets[0] = {crop.offset.x, crop.offset.y, 0};
        blit.srcOffsets[1] = {crop.offset.x + static_cast<i32>(crop.extent.width),
                              crop.offset.y + static_cast<i32>(crop.extent.height), 1};
        blit.dstOffsets[1] = {static_cast<i32>(extent.width), static_cast<i32>(extent.height), 1};
        api.vkCmdBlitImage(commands, input, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image, barrier.newLayout, 1,
                           &blit, VK_FILTER_NEAREST);
    }
    barrier.srcAccessMask = barrier.dstAccessMask;
    barrier.dstAccessMask = VK_ACCESS_2_NONE;
    barrier.oldLayout = barrier.newLayout;
    barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    api.vkCmdPipelineBarrier2(commands, &dependency);
    Check(api.vkEndCommandBuffer(commands), "end commands");
}

Presentation Device::Draw(VkExtent2D pixels, const Source& source) {
    if (!surface) {
        throw Error{"presentation requires a surface", VK_ERROR_INITIALIZATION_FAILED};
    }
    if (!pixels.width || !pixels.height) {
        requested = {};
        return Presentation::Suspended;
    }
    if ((requested.width != pixels.width || requested.height != pixels.height) && !Rebuild(pixels)) {
        return Presentation::Suspended;
    }
    if (std::holds_alternative<PresentImageSource>(source)) {
        VkFormatProperties support{};
        loader.vkGetPhysicalDeviceFormatProperties(physical, format_, &support);
        if (!(support.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT) ||
            (format_ != VK_FORMAT_B8G8R8A8_UNORM && format_ != VK_FORMAT_R8G8B8A8_UNORM)) {
            throw Error{"blit to UNORM swapchain", VK_ERROR_FORMAT_NOT_SUPPORTED};
        }
    }
    Check(api.vkWaitForFences(device, 1, &submitted, VK_TRUE, std::numeric_limits<u64>::max()),
          "wait for clear");
    u32 index{};
    const auto acquire = api.vkAcquireNextImageKHR(device, chain, 1'000'000'000, acquired, {}, &index);
    if (acquire == VK_ERROR_OUT_OF_DATE_KHR || acquire == VK_SUBOPTIMAL_KHR) {
        requested = {};
        if (acquire == VK_ERROR_OUT_OF_DATE_KHR) {
            return Presentation::Retry;
        }
    } else if (acquire == VK_TIMEOUT || acquire == VK_NOT_READY) {
        return Presentation::Retry;
    } else {
        Check(acquire, "acquire image");
    }
    Record(images[index], source);
    VkSemaphoreSubmitInfo wait{};
    wait.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    wait.semaphore = acquired;
    wait.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSemaphoreSubmitInfo signal{};
    signal.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    signal.semaphore = ready[index];
    signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkCommandBufferSubmitInfo buffer{};
    buffer.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    buffer.commandBuffer = commands;
    VkSubmitInfo2 submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    submit.waitSemaphoreInfoCount = 1;
    submit.pWaitSemaphoreInfos = &wait;
    submit.commandBufferInfoCount = 1;
    submit.pCommandBufferInfos = &buffer;
    submit.signalSemaphoreInfoCount = 1;
    submit.pSignalSemaphoreInfos = &signal;
    Check(api.vkResetFences(device, 1, &submitted), "reset submission fence");
    Check(api.vkQueueSubmit2(graphics, 1, &submit, submitted), "submit clear");
    VkPresentInfoKHR info{};
    info.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    info.waitSemaphoreCount = 1;
    info.pWaitSemaphores = &ready[index];
    info.swapchainCount = 1;
    info.pSwapchains = &chain;
    info.pImageIndices = &index;
    const auto result = api.vkQueuePresentKHR(present, &info);
    if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR) {
        requested = {};
        return result == VK_ERROR_OUT_OF_DATE_KHR ? Presentation::Retry : Presentation::Presented;
    }
    Check(result, "present");
    return Presentation::Presented;
}

std::expected<Presentation, Error> Device::PresentImage(VkExtent2D pixels, PresentImageSource source) try {
    if (failure) {
        return std::unexpected(*failure);
    }
    const auto result = Draw(pixels, source);
    Check(api.vkWaitForFences(device, 1, &submitted, VK_TRUE, std::numeric_limits<u64>::max()),
          "retire present source");
    return result;
} catch (const Error& error) {
    api.vkDeviceWaitIdle(device);
    failure = error;
    return std::unexpected(error);
}

std::expected<Presentation, Error> Device::PresentClear(VkExtent2D pixels, VkClearColorValue color) try {
    if (failure) {
        return std::unexpected(*failure);
    }
    return Draw(pixels, color);
} catch (const Error& error) {
    failure = error;
    return std::unexpected(error);
}

} // namespace lichii::gpu::vk
