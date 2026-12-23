#include "gpu/vk/device/surface.hpp"

namespace lichii::gpu::vk {

Surface Describe(const host::NativeSurface& window) {
    if (auto* xcb = std::get_if<host::XcbSurface>(&window); xcb && xcb->connection && xcb->window) {
        return Native<PFN_vkCreateXcbSurfaceKHR>(
            VK_KHR_XCB_SURFACE_EXTENSION_NAME, "vkCreateXcbSurfaceKHR",
            VkXcbSurfaceCreateInfoKHR{.sType = VK_STRUCTURE_TYPE_XCB_SURFACE_CREATE_INFO_KHR,
                                      .pNext = nullptr,
                                      .flags = 0,
                                      .connection = xcb->connection,
                                      .window = xcb->window});
    }
    if (auto* wl = std::get_if<host::WaylandSurface>(&window); wl && wl->display && wl->surface) {
        return Native<PFN_vkCreateWaylandSurfaceKHR>(
            VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME, "vkCreateWaylandSurfaceKHR",
            VkWaylandSurfaceCreateInfoKHR{.sType = VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR,
                                          .pNext = nullptr,
                                          .flags = 0,
                                          .display = wl->display,
                                          .surface = wl->surface});
    }
    return {};
}

} // namespace lichii::gpu::vk
