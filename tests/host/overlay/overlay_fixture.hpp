#pragma once

#include "host/overlay/image.hpp"

#include <volk.h>

#include <array>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace lichii::overlay_test {

constexpr host::overlay::Extent kExtent{37, 23};
constexpr auto kFormat = VK_FORMAT_R8G8B8A8_UNORM;
constexpr auto kHandle = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
constexpr auto kUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
constexpr VkImageSubresourceRange kRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

inline void Check(VkResult result, const char* operation) {
    if (result != VK_SUCCESS) {
        std::fprintf(stderr, "%s: VkResult %d\n", operation, result);
        std::exit(1);
    }
}

struct Image {
    VkImage image{};
    VkDeviceMemory memory{};
    VkImageView view{};
};

struct Fixture {
    VkPhysicalDevice physical{};
    VkDevice device{};
    VkQueue queue{};
    std::uint32_t family{};
    VkCommandPool pool{};
    VkCommandBuffer commands{};
    Image overlay, frame;
    VkBuffer buffer{};
    VkDeviceMemory readback{};
    std::string identity;

    explicit Fixture(VkInstance instance) {
        volkLoadInstance(instance);
        std::uint32_t count = 1;
        Check(vkEnumeratePhysicalDevices(instance, &count, &physical), "select lavapipe");
        VkPhysicalDeviceIDProperties ids{};
        ids.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
        VkPhysicalDeviceDriverProperties driver{};
        driver.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
        driver.pNext = &ids;
        VkPhysicalDeviceProperties2 properties{};
        properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        properties.pNext = &driver;
        vkGetPhysicalDeviceProperties2(physical, &properties);
        if (driver.driverID != VK_DRIVER_ID_MESA_LLVMPIPE) {
            std::fputs("Expected lavapipe\n", stderr);
            std::exit(1);
        }
        std::printf("%s: %s\n", properties.properties.deviceName, driver.driverInfo);
        for (const auto* uuid : {ids.deviceUUID, ids.driverUUID}) {
            for (std::size_t i = 0; i < VK_UUID_SIZE; ++i) {
                identity += std::to_string(uuid[i]) + ":";
            }
        }
        VkPhysicalDeviceExternalImageFormatInfo handle{};
        handle.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO;
        handle.handleType = kHandle;
        VkPhysicalDeviceImageFormatInfo2 format{};
        format.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2;
        format.pNext = &handle;
        format.format = kFormat;
        format.type = VK_IMAGE_TYPE_2D;
        format.tiling = VK_IMAGE_TILING_OPTIMAL;
        format.usage = kUsage;
        VkExternalImageFormatProperties external{};
        external.sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES;
        VkImageFormatProperties2 supported{};
        supported.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2;
        supported.pNext = &external;
        Check(vkGetPhysicalDeviceImageFormatProperties2(physical, &format, &supported),
              "external RGBA8 format");
        constexpr auto kRequired =
            VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT | VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT;
        if ((external.externalMemoryProperties.externalMemoryFeatures & kRequired) != kRequired) {
            std::fputs("OPAQUE_FD image sharing unavailable\n", stderr);
            std::exit(1);
        }

        const float priority = 1;
        VkDeviceQueueCreateInfo queue_info{};
        queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        queue_info.queueFamilyIndex = family;
        queue_info.queueCount = 1;
        queue_info.pQueuePriorities = &priority;
        const char* extension = VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME;
        VkDeviceCreateInfo create{};
        create.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        create.queueCreateInfoCount = 1;
        create.pQueueCreateInfos = &queue_info;
        create.enabledExtensionCount = 1;
        create.ppEnabledExtensionNames = &extension;
        Check(vkCreateDevice(physical, &create, nullptr, &device), "create device");
        volkLoadDevice(device);
        vkGetDeviceQueue(device, family, 0, &queue);
        VkCommandPoolCreateInfo pool_info{};
        pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pool_info.queueFamilyIndex = family;
        Check(vkCreateCommandPool(device, &pool_info, nullptr, &pool), "create pool");
        VkCommandBufferAllocateInfo allocate{};
        allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocate.commandPool = pool;
        allocate.commandBufferCount = 1;
        Check(vkAllocateCommandBuffers(device, &allocate, &commands), "allocate commands");
    }

    ~Fixture() {
        vkDestroyCommandPool(device, pool, nullptr);
        vkDestroyBuffer(device, buffer, nullptr);
        vkFreeMemory(device, readback, nullptr);
        for (auto image : {overlay, frame}) {
            vkDestroyImageView(device, image.view, nullptr);
            vkDestroyImage(device, image.image, nullptr);
            vkFreeMemory(device, image.memory, nullptr);
        }
        vkDestroyDevice(device, nullptr);
    }

    void CreateImage(Image& output, VkImageUsageFlags usage, bool shared, int fd = -1) {
        VkExternalMemoryImageCreateInfo external{};
        external.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
        external.handleTypes = kHandle;
        VkImageCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        info.pNext = shared ? &external : nullptr;
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = kFormat;
        info.extent = {kExtent.width, kExtent.height, 1};
        info.mipLevels = 1;
        info.arrayLayers = 1;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.tiling = VK_IMAGE_TILING_OPTIMAL;
        info.usage = usage;
        Check(vkCreateImage(device, &info, nullptr, &output.image), "create image");
        VkMemoryRequirements requirements;
        vkGetImageMemoryRequirements(device, output.image, &requirements);
        VkExportMemoryAllocateInfo export_info{};
        export_info.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO;
        export_info.handleTypes = kHandle;
        VkImportMemoryFdInfoKHR import_info{};
        import_info.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR;
        import_info.handleType = kHandle;
        import_info.fd = fd;
        VkMemoryDedicatedAllocateInfo dedicated{};
        dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
        dedicated.image = output.image;
        if (shared) {
            dedicated.pNext = fd < 0 ? static_cast<const void*>(&export_info) : &import_info;
        }
        VkMemoryAllocateInfo memory{};
        memory.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        memory.pNext = &dedicated;
        memory.allocationSize = requirements.size;
        memory.memoryTypeIndex = static_cast<std::uint32_t>(std::countr_zero(requirements.memoryTypeBits));
        Check(vkAllocateMemory(device, &memory, nullptr, &output.memory), "allocate image");
        Check(vkBindImageMemory(device, output.image, output.memory, 0), "bind image");
        VkImageViewCreateInfo view{};
        view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        view.image = output.image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = kFormat;
        view.subresourceRange = kRange;
        Check(vkCreateImageView(device, &view, nullptr, &output.view), "create view");
    }

    void Begin() const {
        VkCommandBufferBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        Check(vkBeginCommandBuffer(commands, &begin), "begin commands");
    }

    void Barrier(VkImage image, VkImageLayout before, VkImageLayout after, VkAccessFlags source,
                 VkAccessFlags destination, std::uint32_t from = VK_QUEUE_FAMILY_IGNORED,
                 std::uint32_t to = VK_QUEUE_FAMILY_IGNORED) const {
        VkImageMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barrier.srcAccessMask = source;
        barrier.dstAccessMask = destination;
        barrier.oldLayout = before;
        barrier.newLayout = after;
        barrier.srcQueueFamilyIndex = from;
        barrier.dstQueueFamilyIndex = to;
        barrier.image = image;
        barrier.subresourceRange = kRange;
        vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &barrier);
    }

    void Submit() const {
        Check(vkEndCommandBuffer(commands), "end commands");
        VkSubmitInfo submit{};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &commands;
        Check(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE), "submit commands");
        Check(vkQueueWaitIdle(queue), "wait for completion");
    }
};

} // namespace lichii::overlay_test
