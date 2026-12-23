#include "gpu/vk/buffer/buffers.hpp"

#include "gpu/vk/device/check.hpp"

#include <algorithm>
#include <cstring>
#include <limits>

namespace lichii::gpu::vk {
namespace {

u32 HostMemoryType(const Device& device, u32 allowed) {
    VkPhysicalDeviceMemoryProperties properties{};
    device.Loader().vkGetPhysicalDeviceMemoryProperties(device.Physical(), &properties);
    for (u32 i = 0; i < properties.memoryTypeCount; ++i) {
        if ((allowed & (1u << i)) &&
            (properties.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) {
            return i;
        }
    }
    throw Error{"host-visible pool memory", VK_ERROR_FEATURE_NOT_PRESENT};
}

} // namespace

struct Buffers::Allocation {
    Device& device;
    VkBuffer buffer{};
    VkMappedMemoryRange memory{};
    std::byte* bytes{};
    std::optional<BufferRange> uploaded;

    explicit Allocation(Device& owner) : device{owner} {}

    void Allocate(u64 size) {
        const auto& api = device.Api();
        const auto handle = device.Handle();
        VkBufferCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        info.size = size;
        info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                     VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                     VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                     VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
        buffer = CreateHandle<VkBuffer>("create pool buffer", api.vkCreateBuffer, handle, &info, nullptr);
        VkMemoryRequirements requirements{};
        api.vkGetBufferMemoryRequirements(handle, buffer, &requirements);
        VkMemoryAllocateInfo allocation{};
        allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = HostMemoryType(device, requirements.memoryTypeBits);
        memory.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
        memory.size = VK_WHOLE_SIZE;
        memory.memory =
            CreateHandle<VkDeviceMemory>("allocate pool", api.vkAllocateMemory, handle, &allocation, nullptr);
        Check(api.vkBindBufferMemory(handle, buffer, memory.memory, 0), "bind pool buffer");
        void* mapped{};
        Check(api.vkMapMemory(handle, memory.memory, 0, VK_WHOLE_SIZE, 0, &mapped), "map pool");
        bytes = static_cast<std::byte*>(mapped);
    }

    ~Allocation() {
        const auto& api = device.Api();
        const auto handle = device.Handle();
        if (bytes) {
            api.vkUnmapMemory(handle, memory.memory);
        }
        api.vkDestroyBuffer(handle, buffer, nullptr);
        api.vkFreeMemory(handle, memory.memory, nullptr);
    }
};

Buffers::Buffers(Device& device, std::unique_ptr<memory::Tracker> tracker)
    : device_{device}, tracker_{std::move(tracker)} {}

std::expected<std::unique_ptr<Buffers>, Error> Buffers::Create(Device& device,
                                                               std::unique_ptr<memory::Tracker> tracker) try {
    if (!tracker) {
        return std::unexpected(Error{"register GPU tracking", VK_ERROR_INITIALIZATION_FAILED});
    }
    std::unique_ptr<Buffers> result{new Buffers(device, std::move(tracker))};
    const auto& api = device.Api();
    const auto handle = device.Handle();
    VkCommandPoolCreateInfo pool{};
    pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool.queueFamilyIndex = device.GraphicsFamily();
    result->commands_ = CreateHandle<VkCommandPool>("create buffer commands", api.vkCreateCommandPool, handle,
                                                    &pool, nullptr);
    VkCommandBufferAllocateInfo allocate{};
    allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocate.commandPool = result->commands_;
    allocate.commandBufferCount = 1;
    allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    Check(api.vkAllocateCommandBuffers(handle, &allocate, &result->command_), "allocate buffer commands");
    VkFenceCreateInfo fence{};
    fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    result->complete_ =
        CreateHandle<VkFence>("create buffer fence", api.vkCreateFence, handle, &fence, nullptr);
    return result;
} catch (const Error& error) {
    return std::unexpected(error);
}

Buffers::~Buffers() {
    if (!LandWrites()) {
        device_.Api().vkDeviceWaitIdle(device_.Handle());
    }
    device_.Api().vkDestroyFence(device_.Handle(), complete_, nullptr);
    device_.Api().vkDestroyCommandPool(device_.Handle(), commands_, nullptr);
}

bool Buffers::Map(PoolId id, GuestRange range, std::span<std::byte> checked_rw) try {
    if (failure_ || !tracker_->Map(id, range, checked_rw)) {
        return false;
    }
    auto allocation = std::make_unique<Allocation>(device_);
    allocation->Allocate(range.size);
    pools_.emplace(id, std::move(allocation));
    return true;
} catch (const Error& error) {
    failure_ = error;
    return false;
}

void Buffers::BeginChange(GuestRange range) {
    if (!LandWrites()) {
        device_.Api().vkDeviceWaitIdle(device_.Handle());
    }
    tracker_->BeginChange(range);
}

void Buffers::EndChange(bool committed) {
    tracker_->EndChange(committed);
    std::erase_if(pools_, [&](const auto& item) { return !tracker_->Contains(item.first); });
}

void Buffers::Unmap(GuestRange range) {
    BeginChange(range);
    EndChange(true);
}

bool Buffers::BeginCpu() {
    return LandWrites() && tracker_->BeginCpu();
}

void Buffers::EndCpu() {
    tracker_->EndCpu();
}

bool Buffers::WillWrite(GuestRange range) {
    if (!LandWrites()) {
        return false;
    }
    EndCpu();
    tracker_->Invalidate(range);
    return true;
}

std::optional<BufferRange> Buffers::Resolve(PoolId id, u64 offset, u64 size) {
    if (!LandWrites()) {
        return {};
    }
    return tracker_->Resolve(id, offset, size);
}

std::span<const std::byte> Buffers::View(BufferRange range) {
    return LandWrites() ? tracker_->View(range) : std::span<const std::byte>{};
}

bool Buffers::Write(BufferRange range, std::span<const std::byte> bytes) {
    return LandWrites() && tracker_->Write(range, bytes);
}

VkBuffer Buffers::Upload(BufferRange source) {
    const auto input = View(source);
    if (input.empty()) {
        return VK_NULL_HANDLE;
    }
    auto& src = *pools_.at(source.pool);
    if (src.uploaded != source) {
        std::memcpy(src.bytes + source.offset, input.data(), source.size);
        Check(device_.Api().vkFlushMappedMemoryRanges(device_.Handle(), 1, &src.memory),
              "flush buffer writes");
        src.uploaded = source;
    }
    return src.buffer;
}

bool Buffers::Copy(BufferRange source, BufferRange destination) try {
    if (source.size != destination.size || View(destination).empty() ||
        (source.pool == destination.pool && source.offset < destination.offset + destination.size &&
         destination.offset < source.offset + source.size)) {
        return false;
    }
    const auto src = Upload(source);
    if (!src) {
        return false;
    }
    auto& dst = *pools_.at(destination.pool);
    const auto& api = device_.Api();
    const auto handle = device_.Handle();
    Check(api.vkResetCommandPool(handle, commands_, 0), "reset buffer commands");
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    Check(api.vkBeginCommandBuffer(command_, &begin), "begin buffer commands");
    const VkBufferCopy copy{source.offset, destination.offset, source.size};
    api.vkCmdCopyBuffer(command_, src, dst.buffer, 1, &copy);
    VkMemoryBarrier2 barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo dependency{};
    dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &barrier;
    api.vkCmdPipelineBarrier2(command_, &dependency);
    Check(api.vkEndCommandBuffer(command_), "end buffer commands");
    VkCommandBufferSubmitInfo commands{};
    commands.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    commands.commandBuffer = command_;
    VkSubmitInfo2 submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    submit.commandBufferInfoCount = 1;
    submit.pCommandBufferInfos = &commands;
    Check(api.vkResetFences(handle, 1, &complete_), "reset buffer fence");
    Check(api.vkQueueSubmit2(device_.GraphicsQueue(), 1, &submit, complete_), "submit buffer copy");
    pending_ = destination;
    return true;
} catch (const Error& error) {
    failure_ = error;
    return false;
}

bool Buffers::LandWrites() try {
    if (failure_ || !pending_) {
        return !failure_;
    }
    const auto& api = device_.Api();
    const auto handle = device_.Handle();
    Check(api.vkWaitForFences(handle, 1, &complete_, VK_TRUE, std::numeric_limits<u64>::max()),
          "wait for buffer copy");
    auto& dst = *pools_.at(pending_->pool);
    Check(api.vkInvalidateMappedMemoryRanges(handle, 1, &dst.memory), "invalidate buffer reads");
    if (!tracker_->Write(*pending_, {dst.bytes + pending_->offset, pending_->size})) {
        throw Error{"stale GPU destination", VK_ERROR_UNKNOWN};
    }
    pending_.reset();
    return true;
} catch (const Error& error) {
    failure_ = error;
    return false;
}

} // namespace lichii::gpu::vk
