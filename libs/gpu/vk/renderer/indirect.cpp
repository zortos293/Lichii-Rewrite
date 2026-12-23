// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
#include "gpu/vk/renderer/renderer.hpp"

#include "gpu/vk/pipeline/state.hpp"
#include "gpu/vk/renderer/target.hpp"
#include "gpu/vk/renderer/vertex.hpp"

#include <algorithm>
#include <cstring>
#include <limits>

namespace lichii::gpu::vk {
namespace {

constexpr u32 kMaxDraws = 1u << 18;
constexpr u64 kQuadBytes = 64u << 20;

std::vector<Direct> Decode(Buffers& buffers, const Indirect& args, bool indexed) {
    const auto bytes = buffers.View(args.commands);
    const u32 size = indexed ? sizeof(VkDrawIndexedIndirectCommand) : sizeof(VkDrawIndirectCommand);
    if (!args.max_count || args.max_count > kMaxDraws || args.commands.offset % 4 || args.stride < size ||
        args.stride % 4 || bytes.size() < u64{args.max_count - 1} * args.stride + size) {
        throw Error{"indirect commands", VK_ERROR_FEATURE_NOT_PRESENT};
    }
    u32 count = args.max_count;
    if (args.count) {
        const auto word = buffers.View(*args.count);
        if (word.size() != sizeof(u32) || args.count->offset % 4) {
            throw Error{"indirect count", VK_ERROR_MEMORY_MAP_FAILED};
        }
        std::memcpy(&count, word.data(), sizeof(count));
        count = std::min(count, args.max_count);
    }
    std::vector<Direct> draws;
    draws.reserve(count);
    for (u32 i = 0; i < count; ++i) {
        const auto* record = bytes.data() + u64{i} * args.stride;
        Direct draw{};
        if (indexed) {
            VkDrawIndexedIndirectCommand cmd;
            std::memcpy(&cmd, record, sizeof(cmd));
            draw = {cmd.indexCount, cmd.firstIndex, cmd.instanceCount, cmd.firstInstance, cmd.vertexOffset};
        } else {
            VkDrawIndirectCommand cmd;
            std::memcpy(&cmd, record, sizeof(cmd));
            draw = {cmd.vertexCount, cmd.firstVertex, cmd.instanceCount, cmd.firstInstance};
        }
        if (draw.count && draw.instances) {
            draws.push_back(draw);
        }
    }
    return draws;
}

u32 Width(IndexType type) {
    switch (type) {
    case IndexType::U8:
        return 1;
    case IndexType::U16:
        return 2;
    case IndexType::U32:
        return 4;
    }
    throw Error{"indirect index type", VK_ERROR_FEATURE_NOT_PRESENT};
}

struct Selection {
    std::span<const std::byte> bytes;
    u32 width;
    u32 operator[](u32 position) const {
        u32 index{};
        std::memcpy(&index, bytes.data() + u64{position} * width, width);
        return index;
    }
};

Selection Select(Buffers& buffers, IndexBuffer& indices, const BufferRange& range, Direct& draw) {
    const auto width = Width(indices.type);
    if (u64{draw.first} + draw.count > range.size / width) {
        throw Error{"indirect index bounds", VK_ERROR_FEATURE_NOT_PRESENT};
    }
    const auto selected =
        buffers.Resolve(range.pool, range.offset + u64{draw.first} * width, u64{draw.count} * width);
    if (!selected) {
        throw Error{"indirect index selection", VK_ERROR_MEMORY_MAP_FAILED};
    }
    indices.buffer = *selected;
    draw.first = 0;
    return {buffers.View(*selected), width};
}

u32 Expand(std::span<std::byte> output, const Direct& draw, Selection indices, std::optional<u32> restart,
           bool last) {
    u32 written{};
    std::array<u32, 4> quad{};
    u32 vertices{};
    for (u32 i = 0; i < draw.count; ++i) {
        const auto index = indices.width ? indices[i] : draw.first + i;
        if (restart == index) {
            vertices = 0;
            continue;
        }
        quad[vertices++] = index;
        if (vertices == 4) {
            const auto triangles = last ? std::array{quad[0], quad[1], quad[3], quad[1], quad[2], quad[3]}
                                        : std::array{quad[0], quad[1], quad[2], quad[0], quad[2], quad[3]};
            std::memcpy(output.data() + written * sizeof(u32), triangles.data(), sizeof(triangles));
            written += 6;
            vertices = 0;
        }
    }
    return written;
}

} // namespace

void VulkanRenderer::DrawIndirect(DrawState state, Topology topology, const Indirect& args) {
    const auto draws = Decode(*buffers_, args, state.indices.has_value());
    const auto indices = state.indices;
    if (indices && buffers_->View(indices->buffer).empty()) {
        throw Error{"stale indirect index range", VK_ERROR_MEMORY_MAP_FAILED};
    }
    const bool quads = topology == Topology::Quads;
    const bool last = quads && pipeline::ProvokingLast(Caps(), state, topology);
    if (quads) {
        u64 bytes{};
        for (const auto& draw : draws) {
            bytes += u64{draw.count / 4} * 6 * sizeof(u32);
        }
        if (!bytes) {
            return;
        }
        if (bytes > kQuadBytes) {
            throw Error{"indirect quad index budget", VK_ERROR_FEATURE_NOT_PRESENT};
        }
        quad_indices_ = std::make_unique<HostBuffer>(*device_);
        quad_indices_->Create(bytes, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    }
    const auto& api = device_->Api();
    u32 first{}, issued{};
    for (auto draw : draws) {
        if (draw.first_instance && !Caps().v11.shaderDrawParameters) {
            throw Error{"indirect base instance", VK_ERROR_FEATURE_NOT_PRESENT};
        }
        const auto limit =
            quads ? Caps().properties.limits.maxDrawIndexedIndexValue : std::numeric_limits<u32>::max();
        if (!indices && u64{draw.first} + draw.count - 1 > limit) {
            throw Error{"indirect vertex range", VK_ERROR_FEATURE_NOT_PRESENT};
        }
        Selection selected{};
        if (indices) {
            selected = Select(*buffers_, *state.indices, indices->buffer, draw);
        }
        BindVertexStreams(*device_, *buffers_, commands_, state, draw);
        const auto emit = [&](u32 start, u32 count) {
            if (++issued > kMaxDraws) {
                throw Error{"indirect split draw budget", VK_ERROR_FEATURE_NOT_PRESENT};
            }
            api.vkCmdDrawIndexed(commands_, count, draw.instances, start, draw.base_vertex,
                                 draw.first_instance);
        };
        if (quads) {
            const auto out = quad_indices_->Bytes().subspan(first * sizeof(u32));
            const auto count = Expand(out, draw, selected, indices ? indices->restart : std::nullopt, last);
            api.vkCmdBindIndexBuffer(commands_, quad_indices_->Handle(), 0, VK_INDEX_TYPE_UINT32);
            emit(first, count);
            first += count;
        } else if (indices && indices->restart && topology == Topology::TriangleStrip) {
            u32 start{};
            for (u32 i = 0; i < draw.count; ++i) {
                if (selected[i] == *indices->restart) {
                    if (i - start >= 3) {
                        emit(start, i - start);
                    }
                    start = i + 1;
                }
            }
            if (draw.count - start >= 3) {
                emit(start, draw.count - start);
            }
        } else if (indices) {
            emit(0, draw.count);
        } else {
            api.vkCmdDraw(commands_, draw.count, draw.instances, draw.first, draw.first_instance);
        }
    }
    if (quads) {
        quad_indices_->Flush();
    }
}

} // namespace lichii::gpu::vk
