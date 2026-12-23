#include "gpu/vk/device/surface.hpp"

namespace lichii::gpu::vk {

Surface Describe(const host::NativeSurface& window) {
    if (auto* app = std::get_if<host::AndroidSurface>(&window); app && app->window) {
        return Native<PFN_vkCreateAndroidSurfaceKHR>(
            VK_KHR_ANDROID_SURFACE_EXTENSION_NAME, "vkCreateAndroidSurfaceKHR",
            VkAndroidSurfaceCreateInfoKHR{.sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR,
                                          .pNext = nullptr,
                                          .flags = 0,
                                          .window = app->window});
    }
    return {};
}

} // namespace lichii::gpu::vk
