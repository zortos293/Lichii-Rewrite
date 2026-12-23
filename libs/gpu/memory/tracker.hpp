#pragma once

#include "cpu/fault/fault.hpp"
#include "gpu/draw_state/resources.hpp"

namespace lichii::gpu::memory {

class MappingObserver {
public:
    virtual ~MappingObserver() = default;
    virtual void BeginChange(GuestRange range) = 0;
    virtual void EndChange(bool committed) = 0;
};

class Tracker final : public MappingObserver {
public:
    [[nodiscard]] static std::unique_ptr<Tracker> Create(cpu::Arena arena, u64 host_page);
    ~Tracker() override;
    Tracker(const Tracker&) = delete;
    Tracker& operator=(const Tracker&) = delete;

    [[nodiscard]] bool Map(PoolId id, GuestRange range, std::span<std::byte> checked_rw);
    void BeginChange(GuestRange range) override;
    void EndChange(bool committed) override;
    bool Contains(PoolId id) const;

    [[nodiscard]] bool BeginCpu();
    void EndCpu();
    void Invalidate(GuestRange written);
    [[nodiscard]] std::optional<BufferRange> Resolve(PoolId id, u64 offset, u64 size) const;
    [[nodiscard]] std::span<const std::byte> View(BufferRange range) const;
    [[nodiscard]] bool Write(BufferRange range, std::span<const std::byte> bytes);

private:
    struct Watches;
    Tracker(cpu::Arena arena, u64 host_page);
    std::shared_ptr<Watches> watches_;
    std::unique_ptr<cpu::fault::Registration> token_;
    u64 version_{};
    bool changing_{};
};

} // namespace lichii::gpu::memory
