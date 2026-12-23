#include "gpu/vk/renderer/vertex.hpp"

#include <algorithm>
#include <cstring>
#include <limits>

namespace lichii::gpu::vk {
namespace {

u64 BindIndices(const Device& device, Buffers& buffers, VkCommandBuffer commands, const IndexBuffer& indices,
                const Direct& draw) {
    const auto bind = [&]<class T>(VkIndexType type) {
        const auto& range = indices.buffer;
        if (range.offset % sizeof(T) || u64(draw.first) + draw.count > range.size / sizeof(T)) {
            throw Error{"index fetch bounds or alignment", VK_ERROR_FEATURE_NOT_PRESENT};
        }
        const auto bytes = buffers.View(range);
        if (bytes.empty()) {
            throw Error{"stale index buffer", VK_ERROR_MEMORY_MAP_FAILED};
        }
        const auto selected = bytes.subspan(u64(draw.first) * sizeof(T), u64(draw.count) * sizeof(T));
        const auto limit = device.Caps().properties.limits.maxDrawIndexedIndexValue;
        u64 vertex_end{};
        for (std::size_t offset = 0; offset < selected.size(); offset += sizeof(T)) {
            T index;
            std::memcpy(&index, selected.data() + offset, sizeof(T));
            if (indices.restart == index) {
                continue;
            }
            const i64 vertex = i64(index) + draw.base_vertex;
            if (index > limit || vertex < 0 || vertex > std::numeric_limits<u32>::max()) {
                throw Error{"indexed vertex outside range", VK_ERROR_FEATURE_NOT_PRESENT};
            }
            vertex_end = std::max(vertex_end, u64(vertex) + 1);
        }
        const auto buffer = buffers.Upload(range);
        if (!buffer) {
            throw Error{"index buffer upload", VK_ERROR_MEMORY_MAP_FAILED};
        }
        device.Api().vkCmdBindIndexBuffer(commands, buffer, range.offset, type);
        return vertex_end;
    };
    switch (indices.type) {
    case IndexType::U8:
        return bind.operator()<u8>(VK_INDEX_TYPE_UINT8_KHR);
    case IndexType::U16:
        return bind.operator()<u16>(VK_INDEX_TYPE_UINT16);
    case IndexType::U32:
        return bind.operator()<u32>(VK_INDEX_TYPE_UINT32);
    }
    throw Error{"index type", VK_ERROR_FEATURE_NOT_PRESENT};
}

void CheckFetch(const VertexStream& stream, const Attribute& attr, const Direct& draw, u64 vertex_end) {
    using enum Format;
    if (attr.format != R32Float && attr.format != Rg32Float && attr.format != Rgb32Float &&
        attr.format != Rgba32Float) {
        throw Error{"vertex float format", VK_ERROR_FORMAT_NOT_SUPPORTED};
    }
    if ((stream.buffer.offset + attr.offset) % sizeof(f32) || stream.stride % sizeof(f32)) {
        throw Error{"vertex fetch alignment", VK_ERROR_FEATURE_NOT_PRESENT};
    }
    if (!draw.count || !draw.instances || !vertex_end) {
        return;
    }
    const auto last =
        stream.instance_divisor ? u64(draw.first_instance) + draw.instances - 1 : vertex_end - 1;
    const auto end = u64(attr.offset) + BlockFor(attr.format)->bytes;
    if (last > std::numeric_limits<u32>::max() || end > stream.buffer.size ||
        last * stream.stride > stream.buffer.size - end) {
        throw Error{"vertex fetch bounds", VK_ERROR_FEATURE_NOT_PRESENT};
    }
}

} // namespace

void BindVertexStreams(const Device& device, Buffers& buffers, VkCommandBuffer commands,
                       const DrawState& state, const Direct& draw) {
    const auto vertex_end = state.indices ? BindIndices(device, buffers, commands, *state.indices, draw)
                                          : u64(draw.first) + draw.count;
    for (const auto& stream : state.streams) {
        for (const auto& attr : state.attributes) {
            if (attr.stream == stream.slot) {
                CheckFetch(stream, attr, draw, vertex_end);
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
