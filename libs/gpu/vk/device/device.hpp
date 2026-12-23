#pragma once

#include "gpu/vk/device/capabilities.hpp"
#include "host/window/native/surface.hpp"

#include <volk.h>

#include <expected>
#include <memory>

namespace lichii::gpu::vk {

struct Error {
    std::string_view operation;
    VkResult result;
};

enum class Presentation : u8 { Presented, Suspended, Retry };

class Device {
public:
    static std::expected<std::unique_ptr<Device>, Error> Open(const host::NativeSurface& window,
                                                              Overrides ignore = {});
    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;
    ~Device();

    const Capabilities& Caps() const { return caps; }
    const Quirks& Policy() const { return quirks; }
    VkDevice Handle() const { return device; }
    VkPhysicalDevice Physical() const { return physical; }
    const VolkInstanceTable& Loader() const { return loader; }
    VkQueue GraphicsQueue() const { return graphics; }
    u32 GraphicsFamily() const { return families.graphics; }
    const VolkDeviceTable& Api() const { return api; }
    VkExtent2D Extent() const { return extent; }

    [[nodiscard]] std::expected<Presentation, Error> PresentClear(VkExtent2D pixels, VkClearColorValue color);

private:
    Device() = default;
    void Select(Overrides ignore);
    void CreateDevice();
    void ReleaseSwapchain();
    bool Rebuild(VkExtent2D pixels);
    void Record(VkImage image, VkClearColorValue color);
    Presentation Draw(VkExtent2D pixels, VkClearColorValue color);

    VkInstance instance{};
    VolkInstanceTable loader{};
    VkSurfaceKHR surface{};
    VkPhysicalDevice physical{};
    Capabilities caps;
    Quirks quirks{};
    Queues families{};
    bool portability{};
    VkDevice device{};
    VolkDeviceTable api{};
    VkQueue graphics{}, present{};
    VkCommandPool pool{};
    VkCommandBuffer commands{};
    VkFence submitted{};
    VkSemaphore acquired{};
    VkSwapchainKHR chain{};
    VkExtent2D requested{}, extent{};
    std::vector<VkImage> images;
    std::vector<VkSemaphore> ready;
    std::optional<Error> failure;
};

} // namespace lichii::gpu::vk
