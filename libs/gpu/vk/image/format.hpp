#pragma once

#include "gpu/draw_state/resources.hpp"

#include <vulkan/vulkan_core.h>

namespace lichii::gpu::vk {

[[nodiscard]] VkFormat HostFormat(Format format);

} // namespace lichii::gpu::vk
