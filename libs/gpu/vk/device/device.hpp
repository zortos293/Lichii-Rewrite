#pragma once

#include "gpu/vk/device/capabilities.hpp"
#include "host/window/native/surface.hpp"

#include <volk.h>

#include <expected>
#include <memory>
#include <variant>

namespace lichii::gpu::vk {

struct Surface;

struct Error {
    std::string_view operation;
    VkResult result;
};

enum class Presentation : u8 { Presented, Suspended, Retry };

struct PresentImageSource {
    VkImage image;
    VkRect2D crop;
};

class Device {
public:
    static std::expected<std::unique_ptr<Device>, Error> Open(const host::NativeSurface& window,
                                                              Overrides ignore = {});
    static std::expected<std::unique_ptr<Device>, Error> OpenHeadless(Overrides ignore = {});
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
    [[nodiscard]] std::expected<Presentation, Error> PresentImage(VkExtent2D pixels,
                                                                  PresentImageSource source);

private:
    Device() = default;
    static std::expected<std::unique_ptr<Device>, Error> Create(const Surface& native, Overrides ignore);
    void Select(Overrides ignore);
    void CreateDevice();
    void ReleaseSwapchain();
    bool Rebuild(VkExtent2D pixels);
    using Source = std::variant<VkClearColorValue, PresentImageSource>;
    void Record(VkImage image, const Source& source);
    Presentation Draw(VkExtent2D pixels, const Source& source);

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
    VkFormat format_{};
    VkExtent2D requested{}, extent{};
    std::vector<VkImage> images;
    std::vector<VkSemaphore> ready;
    std::optional<Error> failure;
};

} // namespace lichii::gpu::vk
