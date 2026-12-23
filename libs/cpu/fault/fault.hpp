#pragma once

#include <expected>
#include <memory>
#include <optional>

#include "cpu/cpu.hpp"

namespace lichii::cpu::fault {

enum class Error { InvalidArena, Busy, InstallFailed };

class GpuTracker {
public:
    virtual ~GpuTracker() = default;
    // In a signal handler: async-signal-safe only. Return true only after repairing a tracked page.
    virtual bool Repair(u64 guest_address, Access access) noexcept = 0;
};

class Registration {
public:
    ~Registration();
    Registration(const Registration&) = delete;
    Registration& operator=(const Registration&) = delete;

private:
    friend std::unique_ptr<Registration> RegisterGpu(Arena, std::shared_ptr<GpuTracker>);
    Registration() = default;
    std::byte* base_{};
};

// Register before Run. Null on conflict or invalid input. Active runs keep their tracker until exit.
[[nodiscard]] std::unique_ptr<Registration> RegisterGpu(Arena arena, std::shared_ptr<GpuTracker> tracker);

using Entry = void (&)(void*) noexcept;
// Only generated code and jump-safe frames. A fault exits without unwinding; report it after Run.
[[nodiscard]] std::expected<std::optional<Exception>, Error> Run(Arena arena, Entry entry, void* context);

// Suspend the guest boundary during host callbacks. Never jump out of this scope.
class HostScope {
public:
    HostScope() noexcept;
    ~HostScope();
    HostScope(const HostScope&) = delete;
    HostScope& operator=(const HostScope&) = delete;

private:
    struct Frame* frame_;
};

} // namespace lichii::cpu::fault
