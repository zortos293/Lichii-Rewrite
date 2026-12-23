#pragma once

#include "gpu/draw_state/draw_state.hpp"
#include "gpu/vk/renderer/target.hpp"

namespace lichii::gpu::vk {

u32 FeedbackStride(std::span<const u32> module);

class FeedbackCapture {
public:
    FeedbackCapture(Device& device, Buffers& buffers, const DrawState& state, u32 stride);
    void Begin(VkCommandBuffer commands);
    void End(VkCommandBuffer commands);
    void Readback(VkCommandBuffer commands);
    void Commit(Buffers& buffers);

private:
    Device& device_;
    HostBuffer staging_;
    FeedbackTarget target_;
};

} // namespace lichii::gpu::vk
