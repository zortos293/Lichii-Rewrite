#pragma once

#include "gpu/draw_state/draw_state.hpp"
#include "gpu/vk/buffer/buffers.hpp"

namespace lichii::gpu::vk {

void BindVertexStreams(const Device& device, Buffers& buffers, VkCommandBuffer commands,
                       const DrawState& state, const Direct& draw);

} // namespace lichii::gpu::vk
