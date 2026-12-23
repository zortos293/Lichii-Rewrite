#include "gpu/vk/renderer/feedback.hpp"

#include <algorithm>
#include <cstring>

namespace lichii::gpu::vk {

u32 FeedbackStride(std::span<const u32> module) {
    if (module.size() < 5) {
        return 0;
    }
    constexpr u32 kEntryPoint = 15, kExecutionMode = 16, kFunction = 54, kDecorate = 71;
    constexpr u32 kXfb = 11, kXfbBuffer = 36, kXfbStride = 37;
    u32 entry{}, stride{};
    bool feedback{}, output{};
    for (auto words = module.subspan(5); !words.empty();) {
        const auto count = words[0] >> 16, op = words[0] & 0xffff;
        if (!count || count > words.size()) {
            return 0;
        }
        if (op == kEntryPoint && count >= 5 && !words[1] && words[3] == 0x6e69616d && !words[4]) {
            entry = words[2];
        } else if (op == kExecutionMode && count == 3 && entry && words[1] == entry && words[2] == kXfb) {
            feedback = true;
        } else if (op == kDecorate && count == 4 && words[2] == kXfbBuffer) {
            if (words[3]) {
                return 0;
            }
            output = true;
        } else if (op == kDecorate && count == 4 && words[2] == kXfbStride) {
            if (!words[3] || (stride && words[3] != stride)) {
                return 0;
            }
            stride = words[3];
        } else if (op == kFunction) {
            break;
        }
        words = words.subspan(count);
    }
    return feedback && output ? stride : 0;
}

FeedbackCapture::FeedbackCapture(Device& device, Buffers& buffers, const DrawState& state, u32 stride)
    : device_{device}, staging_{device}, target_{*state.feedback} {
    const auto& [output, counter] = target_;
    const auto intersects = [](BufferRange a, BufferRange b) {
        return a.pool == b.pool && a.offset < b.offset + b.size && b.offset < a.offset + a.size;
    };
    const auto attachment = [&](BufferRange range) {
        return intersects(range, state.colors[0]->image.storage) ||
               (state.depth && intersects(range, state.depth->storage));
    };
    if (!stride || stride % 4 || stride > device.Caps().FeedbackStride() ||
        output.size > device.Caps().feedback.maxTransformFeedbackBufferSize || output.size > (64u << 20) ||
        !output.size || output.offset % 4 || output.size % 4 || counter.offset % 4 || counter.size != 4 ||
        intersects(output, counter) || attachment(output) || attachment(counter)) {
        throw Error{"transform feedback bindings", VK_ERROR_FEATURE_NOT_PRESENT};
    }
    const auto data = buffers.View(output), cursor = buffers.View(counter);
    if (data.empty() || cursor.empty()) {
        throw Error{"stale transform feedback buffers", VK_ERROR_UNKNOWN};
    }
    u32 offset;
    std::memcpy(&offset, cursor.data(), sizeof(offset));
    if (offset > output.size || offset % stride) {
        throw Error{"transform feedback cursor", VK_ERROR_FEATURE_NOT_PRESENT};
    }
    staging_.Create(output.size + 4, VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT |
                                         VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT);
    std::ranges::copy(data, staging_.Bytes().begin());
    std::ranges::copy(cursor, staging_.Bytes().last(4).begin());
    staging_.Flush();
}

void FeedbackCapture::Begin(VkCommandBuffer commands) {
    const auto buffer = staging_.Handle();
    const VkDeviceSize offset{}, size = target_.output.size;
    device_.Api().vkCmdBindTransformFeedbackBuffersEXT(commands, 0, 1, &buffer, &offset, &size);
    device_.Api().vkCmdBeginTransformFeedbackEXT(commands, 0, 1, &buffer, &size);
}

void FeedbackCapture::End(VkCommandBuffer commands) {
    const auto buffer = staging_.Handle();
    const VkDeviceSize offset = target_.output.size;
    device_.Api().vkCmdEndTransformFeedbackEXT(commands, 0, 1, &buffer, &offset);
}

void FeedbackCapture::Readback(VkCommandBuffer commands) {
    VkMemoryBarrier2 barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFORM_FEEDBACK_BIT_EXT;
    barrier.srcAccessMask =
        VK_ACCESS_2_TRANSFORM_FEEDBACK_WRITE_BIT_EXT | VK_ACCESS_2_TRANSFORM_FEEDBACK_COUNTER_WRITE_BIT_EXT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo dependency{};
    dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &barrier;
    device_.Api().vkCmdPipelineBarrier2(commands, &dependency);
}

void FeedbackCapture::Commit(Buffers& buffers) {
    staging_.Invalidate();
    const auto bytes = staging_.Bytes();
    if (!buffers.Write(target_.output, bytes.first(target_.output.size)) ||
        !buffers.Write(target_.counter, bytes.last(4))) {
        throw Error{"land transform feedback", VK_ERROR_UNKNOWN};
    }
}

} // namespace lichii::gpu::vk
