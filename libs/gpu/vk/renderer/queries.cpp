#include "gpu/vk/renderer/renderer.hpp"

#include "gpu/vk/device/check.hpp"

#include <limits>

namespace lichii::gpu::vk {

void VulkanRenderer::CreateQueries() {
    const auto create = [&](VkQueryType type) {
        VkQueryPoolCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
        info.queryType = type;
        info.queryCount = 1;
        return CreateHandle<VkQueryPool>("renderer query", device_->Api().vkCreateQueryPool,
                                         device_->Handle(), &info, nullptr);
    };
    if (Caps().features.occlusionQueryPrecise) {
        occlusion_ = create(VK_QUERY_TYPE_OCCLUSION);
    }
    const auto families = device_->Loader().vkGetPhysicalDeviceQueueFamilyProperties;
    u32 count{};
    families(device_->Physical(), &count, nullptr);
    std::vector<VkQueueFamilyProperties> properties(count);
    families(device_->Physical(), &count, properties.data());
    const auto bits = properties[device_->GraphicsFamily()].timestampValidBits;
    if (bits) {
        timestamp_mask_ = std::numeric_limits<u64>::max() >> (64 - bits);
        timestamps_ = create(VK_QUERY_TYPE_TIMESTAMP);
    }
}

u64 VulkanRenderer::QueryResult(VkQueryPool pool) {
    u64 value{};
    Check(device_->Api().vkGetQueryPoolResults(device_->Handle(), pool, 0, 1, sizeof(value), &value,
                                               sizeof(value),
                                               VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT),
          "read renderer query");
    return value;
}

std::optional<u64> VulkanRenderer::SamplesPassed(QueueId queue) {
    std::optional<u64> result;
    Run([&] {
        if (occlusion_) {
            Drain();
            result = samples_[queue];
        }
    });
    return result;
}

std::optional<u64> VulkanRenderer::TimestampNanoseconds() {
    std::optional<u64> result;
    Run([&] {
        if (!timestamps_) {
            return;
        }
        Drain();
        Begin();
        const auto& api = device_->Api();
        api.vkCmdResetQueryPool(commands_, timestamps_, 0, 1);
        api.vkCmdWriteTimestamp2(commands_, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, timestamps_, 0);
        Send(commands_);
        Drain();
        const auto tick = QueryResult(timestamps_);
        if (last_tick_) {
            elapsed_ticks_ += (tick - *last_tick_) & timestamp_mask_;
        }
        last_tick_ = tick;
        result =
            static_cast<u64>(static_cast<double>(elapsed_ticks_) * Caps().properties.limits.timestampPeriod);
    });
    return result;
}

} // namespace lichii::gpu::vk
