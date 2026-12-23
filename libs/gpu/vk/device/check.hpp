#pragma once

#include "gpu/vk/device/device.hpp"

namespace lichii::gpu::vk {

inline void Check(VkResult result, std::string_view operation) {
    if (result != VK_SUCCESS) {
        throw Error{operation, result};
    }
}

template <typename T, typename Create, typename... Args>
T CreateHandle(std::string_view operation, const Create& create, Args... args) {
    T handle{};
    Check(create(args..., &handle), operation);
    return handle;
}

template <typename T, typename Query>
std::vector<T> Enumerate(std::string_view operation, Query query) {
    std::vector<T> items;
    for (;;) {
        u32 count{};
        Check(query(&count, nullptr), operation);
        if (!count) {
            return {};
        }
        items.resize(count);
        const auto result = query(&count, items.data());
        if (result != VK_INCOMPLETE) {
            Check(result, operation);
            items.resize(count);
            return items;
        }
    }
}

std::optional<VkSurfaceFormatKHR> SurfaceFormat(const VolkInstanceTable& loader, VkPhysicalDevice physical,
                                                VkSurfaceKHR surface);

} // namespace lichii::gpu::vk
