#include "gpu/vk/device/surface.hpp"

namespace lichii::gpu::vk {

Surface Describe(const host::NativeSurface& window) {
    if (auto* win = std::get_if<host::Win32Surface>(&window); win && win->instance && win->window) {
        return Native<PFN_vkCreateWin32SurfaceKHR>(
            VK_KHR_WIN32_SURFACE_EXTENSION_NAME, "vkCreateWin32SurfaceKHR",
            VkWin32SurfaceCreateInfoKHR{.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR,
                                        .pNext = nullptr,
                                        .flags = 0,
                                        .hinstance = static_cast<HINSTANCE>(win->instance),
                                        .hwnd = static_cast<HWND>(win->window)});
    }
    return {};
}

} // namespace lichii::gpu::vk
