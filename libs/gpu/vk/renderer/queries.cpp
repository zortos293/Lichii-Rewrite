#include "gpu/vk/renderer/renderer.hpp"

#include "gpu/vk/device/check.hpp"

#include <limits>

namespace lichii::gpu::vk {

TimestampClock::TimestampClock(u32 valid_bits, f32 period)
    : mask_{std::numeric_limits<u64>::max() >> (64 - valid_bits)}, period_{period} {}

std::optional<u64> TimestampClock::Read(u64 tick, Time submitted, Time completed) {
    if (last_submission_) {
        const std::chrono::duration<double, std::nano> bound = completed - *last_submission_;
        if (bound.count() >= (static_cast<double>(mask_) + 1) * period_) {
            return {};
        }
        elapsed_ += (tick - last_tick_) & mask_;
    }
    last_submission_ = submitted;
    last_tick_ = tick;
    return static_cast<u64>(static_cast<double>(elapsed_) * period_);
}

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
        clock_.emplace(bits, Caps().properties.limits.timestampPeriod);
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
        const auto submitted = std::chrono::steady_clock::now();
        Send(commands_);
        Drain();
        result = clock_->Read(QueryResult(timestamps_), submitted, std::chrono::steady_clock::now());
    });
    return result;
}

} // namespace lichii::gpu::vk
