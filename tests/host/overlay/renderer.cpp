#include "overlay_fixture.hpp"

#include "gpu/vk/overlay/compositor.hpp"

#include <unistd.h>

namespace lichii::overlay_test {

#include "composite.inc"

using Pixel = host::overlay::PremultipliedRgba8;
constexpr auto kSize = kExtent.width * kExtent.height * sizeof(Pixel);

void CreateReadback(Fixture& gpu) {
    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = kSize;
    info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    Check(vkCreateBuffer(gpu.device, &info, nullptr, &gpu.buffer), "create readback buffer");
    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(gpu.device, gpu.buffer, &requirements);
    VkPhysicalDeviceMemoryProperties memory;
    vkGetPhysicalDeviceMemoryProperties(gpu.physical, &memory);
    constexpr auto kHost = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (std::uint32_t i = 0; i < memory.memoryTypeCount; ++i) {
        if ((requirements.memoryTypeBits & (1U << i)) &&
            (memory.memoryTypes[i].propertyFlags & kHost) == kHost) {
            VkMemoryAllocateInfo allocate{};
            allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            allocate.allocationSize = requirements.size;
            allocate.memoryTypeIndex = i;
            Check(vkAllocateMemory(gpu.device, &allocate, nullptr, &gpu.readback), "allocate buffer");
            Check(vkBindBufferMemory(gpu.device, gpu.buffer, gpu.readback, 0), "bind buffer");
            return;
        }
    }
    std::fputs("No coherent readback type\n", stderr);
    std::exit(1);
}

bool CheckPixels(const Fixture& gpu) {
    void* data{};
    Check(vkMapMemory(gpu.device, gpu.readback, 0, kSize, 0, &data), "map readback");
    const auto* pixels = static_cast<const Pixel*>(data);
    std::uint32_t wrong = 0;
    for (std::uint32_t y = 0; y < kExtent.height; ++y) {
        for (std::uint32_t x = 0; x < kExtent.width; ++x) {
            Pixel expected{0, 255, 64, 255};
            if (x >= 2 && x < 13 && y >= 3 && y < 8) {
                expected = {128, 127, 32, 255};
            } else if (x >= 21 && y >= 14) {
                expected = {18, 86, 239, 255};
            }
            const auto actual = pixels[y * kExtent.width + x];
            if (expected == actual) {
                continue;
            }
            if (wrong == 0) {
                std::fprintf(stderr, "First mismatch at %u,%u: RGBA %u,%u,%u,%u\n", x, y, actual.red,
                             actual.green, actual.blue, actual.alpha);
            }
            ++wrong;
        }
    }
    vkUnmapMemory(gpu.device, gpu.readback);
    std::printf("QML Vulkan OPAQUE_FD, host wait: %u/%u pixels wrong\n", wrong,
                kExtent.width * kExtent.height);
    return wrong == 0;
}

bool Composite(VkInstance instance, const char* identity) {
    Fixture gpu{instance};
    if (gpu.identity != identity) {
        std::fputs("Device or driver UUID mismatch\n", stderr);
        return false;
    }
    gpu.CreateImage(gpu.overlay, kUsage, true, STDIN_FILENO);
    gpu.CreateImage(gpu.frame,
                    VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                    false);
    CreateReadback(gpu);
    VolkDeviceTable api{};
    volkLoadDeviceTable(&api, gpu.device);
    auto pass =
        gpu::vk::OverlayCompositor::Create(api, gpu.device, kComposite, gpu.overlay.view, gpu.frame.view);
    if (!pass) {
        Check(pass.error(), "create compositor");
    }
    gpu.Begin();
    gpu.Barrier(gpu.overlay.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, 0,
                VK_ACCESS_SHADER_READ_BIT, VK_QUEUE_FAMILY_EXTERNAL, gpu.family);
    gpu.Barrier(gpu.frame.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0,
                VK_ACCESS_TRANSFER_WRITE_BIT);
    constexpr VkClearColorValue kBackground{.float32 = {0, 1, 64.0F / 255.0F, 1}};
    vkCmdClearColorImage(gpu.commands, gpu.frame.image, VK_IMAGE_LAYOUT_GENERAL, &kBackground, 1, &kRange);
    gpu.Barrier(gpu.frame.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    (*pass)->Record(gpu.commands, kExtent);
    gpu.Barrier(gpu.frame.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {kExtent.width, kExtent.height, 1};
    vkCmdCopyImageToBuffer(gpu.commands, gpu.frame.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, gpu.buffer, 1,
                           &copy);
    VkMemoryBarrier host{};
    host.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(gpu.commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
                         &host, 0, nullptr, 0, nullptr);
    gpu.Submit();
    return CheckPixels(gpu);
}

} // namespace lichii::overlay_test

int main(int argc, char** argv) {
    using namespace lichii::overlay_test;
    Check(volkInitialize(), "initialize loader");
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo create{};
    create.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    create.pApplicationInfo = &app;
    VkInstance instance{};
    Check(vkCreateInstance(&create, nullptr, &instance), "create instance");
    const bool passed = argc == 2 && Composite(instance, argv[1]);
    vkDestroyInstance(instance, nullptr);
    return passed ? 0 : 1;
}
