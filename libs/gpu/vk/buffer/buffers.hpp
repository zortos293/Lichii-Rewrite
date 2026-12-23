#pragma once

#include "gpu/memory/tracker.hpp"
#include "gpu/vk/device/device.hpp"

#include <map>

namespace lichii::gpu::vk {

class Buffers final : public memory::MappingObserver {
public:
    [[nodiscard]] static std::expected<std::unique_ptr<Buffers>, Error>
    Create(Device& device, std::unique_ptr<memory::Tracker> tracker);
    Buffers(const Buffers&) = delete;
    Buffers& operator=(const Buffers&) = delete;
    ~Buffers() override;

    [[nodiscard]] bool Map(PoolId id, GuestRange range, std::span<std::byte> checked_rw);
    void BeginChange(GuestRange range) override;
    void EndChange(bool committed) override;
    void Unmap(GuestRange range);
    [[nodiscard]] bool BeginCpu();
    void EndCpu();
    [[nodiscard]] bool WillWrite(GuestRange range);

    [[nodiscard]] std::optional<BufferRange> Resolve(PoolId id, u64 offset, u64 size);
    [[nodiscard]] std::span<const std::byte> View(BufferRange range);
    [[nodiscard]] bool Write(BufferRange range, std::span<const std::byte> bytes);
    [[nodiscard]] VkBuffer Upload(BufferRange source);
    [[nodiscard]] bool Copy(BufferRange source, BufferRange destination);
    [[nodiscard]] bool LandWrites();
    [[nodiscard]] const std::optional<Error>& Failure() const { return failure_; }

private:
    struct Allocation;
    Buffers(Device& device, std::unique_ptr<memory::Tracker> tracker);
    Device& device_;
    std::unique_ptr<memory::Tracker> tracker_;
    std::map<PoolId, std::unique_ptr<Allocation>> pools_;
    VkCommandPool commands_{};
    VkCommandBuffer command_{};
    VkFence complete_{};
    std::optional<BufferRange> pending_;
    std::optional<Error> failure_;
};

} // namespace lichii::gpu::vk
