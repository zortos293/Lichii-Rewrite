#pragma once

#include "gpu/vk/pipeline/pipeline.hpp"

namespace lichii::gpu::vk::pipeline {

u32 PatchLocations(const VkPhysicalDeviceLimits& limits, u32 points, std::span<const u32> vertex,
                   std::span<const u32> evaluation, std::span<const u32> fragment);
std::vector<u32> ControlShader(u32 points, u32 locations);

} // namespace lichii::gpu::vk::pipeline
