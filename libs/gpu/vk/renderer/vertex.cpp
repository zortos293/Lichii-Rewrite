#include "gpu/vk/renderer/vertex.hpp"

#include <limits>

namespace lichii::gpu::vk {
namespace {

void CheckFetch(const VertexStream& stream, const Attribute& attr, const Direct& draw) {
    using enum Format;
    if (attr.format != R32Float && attr.format != Rg32Float && attr.format != Rgb32Float &&
        attr.format != Rgba32Float) {
        throw Error{"vertex float format", VK_ERROR_FORMAT_NOT_SUPPORTED};
    }
    if ((stream.buffer.offset + attr.offset) % sizeof(f32) || stream.stride % sizeof(f32)) {
        throw Error{"vertex fetch alignment", VK_ERROR_FEATURE_NOT_PRESENT};
    }
    if (!draw.count || !draw.instances) {
        return;
    }
    const auto last = stream.instance_divisor ? u64(draw.first_instance) + draw.instances - 1
                                              : u64(draw.first) + draw.count - 1;
    const auto end = u64(attr.offset) + BlockFor(attr.format)->bytes;
    if (last > std::numeric_limits<u32>::max() || end > stream.buffer.size ||
        last * stream.stride > stream.buffer.size - end) {
        throw Error{"vertex fetch bounds", VK_ERROR_FEATURE_NOT_PRESENT};
    }
}

} // namespace

void BindVertexStreams(const Device& device, Buffers& buffers, VkCommandBuffer commands,
                       const DrawState& state, const Direct& draw) {
    for (const auto& stream : state.streams) {
        for (const auto& attr : state.attributes) {
            if (attr.stream == stream.slot) {
                CheckFetch(stream, attr, draw);
            }
        }
        const auto buffer = buffers.Upload(stream.buffer);
        if (!buffer) {
            throw Error{"stale vertex stream", VK_ERROR_MEMORY_MAP_FAILED};
        }
        const VkDeviceSize offset = stream.buffer.offset;
        device.Api().vkCmdBindVertexBuffers(commands, stream.slot, 1, &buffer, &offset);
    }
}

} // namespace lichii::gpu::vk
