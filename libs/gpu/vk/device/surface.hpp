#pragma once

#include "host/window/native/surface.hpp"

#include <vulkan/vulkan.h>

#include <functional>

namespace lichii::gpu::vk {

struct Surface {
    const char* extension{};
    std::function<VkResult(VkInstance, PFN_vkGetInstanceProcAddr, VkSurfaceKHR*)> create;
};

template <typename Create, typename Info>
Surface Native(const char* extension, const char* name, Info info) {
    return {extension, [=](VkInstance instance, PFN_vkGetInstanceProcAddr resolve, VkSurfaceKHR* output) {
                auto create = reinterpret_cast<Create>(resolve(instance, name));
                return create ? create(instance, &info, nullptr, output) : VK_ERROR_EXTENSION_NOT_PRESENT;
            }};
}

Surface Describe(const host::NativeSurface& window);

} // namespace lichii::gpu::vk
