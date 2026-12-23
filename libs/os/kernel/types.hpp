#pragma once

#include <array>
#include <chrono>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <type_traits>

#include "os/kernel/handle_table.hpp"
#include "os/kernel/object.hpp"
#include "os/kernel/result.hpp"

namespace lichii::cpu {
class Process;
class Thread;
} // namespace lichii::cpu

// The kernel types that every part of libs/os shares. See libs/os/kernel/README.md.
namespace lichii::os {

enum class Platform : u8 { Switch, Switch2 };

struct Firmware {
    u8 major = 0;
    u8 minor = 0;
    u8 micro = 0;

    auto operator<=>(const Firmware&) const = default;
};

// What the console says it runs, which decides the layout of version-gated commands.
inline constexpr Firmware kReportedFirmware{23, 0, 0};

// ---------------------------------------------------------------- memory

enum class MemoryPermission : u32 {
    None = 0,
    Read = 1,
    Write = 2,
    ReadWrite = 3,
    Execute = 4,
    ReadExecute = 5,
    DontCare = 1 << 28,
};

// The low byte of svcQueryMemory's state. The flags above it follow from it.
enum class MemoryType : u8 {
    Free = 0x00,
    Io = 0x01,
    Static = 0x02,
    Code = 0x03,
    CodeData = 0x04,
    Normal = 0x05,
    Shared = 0x06,
    Alias = 0x07,
    AliasCode = 0x08,
    AliasCodeData = 0x09,
    Ipc = 0x0A,
    Stack = 0x0B,
    ThreadLocal = 0x0C,
    Transferred = 0x0D,
    SharedTransferred = 0x0E,
    SharedCode = 0x0F,
    Inaccessible = 0x10,
    NonSecureIpc = 0x11,
    NonDeviceIpc = 0x12,
    Kernel = 0x13,
    GeneratedCode = 0x14,
    CodeOut = 0x15,
    Coverage = 0x16,
    Insecure = 0x17,
};

struct MemoryInfo {
    u64 address = 0;
    u64 size = 0;
    MemoryType type = MemoryType::Free;
    MemoryPermission permission = MemoryPermission::None;
    u32 attribute = 0;
};

// A process's guest memory: one host range where guest address A is at Base() + A. libs/os/kernel/memory
// implements it. A pointer from Access is good until the guest unmaps the range, so do not keep one.
class AddressSpace {
public:
    virtual ~AddressSpace() = default;
    AddressSpace(const AddressSpace&) = delete;
    AddressSpace& operator=(const AddressSpace&) = delete;

    // For the CPU and the GPU, which map the whole range. Everything else goes through Access.
    u8* Base() const { return base_; }
    u64 Size() const { return size_; }

    // Null unless all of the range is mapped with at least these permissions. An empty range always succeeds.
    [[nodiscard]] u8* Access(u64 address, u64 size, MemoryPermission needed) const {
        if (size == 0) {
            return base_;
        }
        const bool inside = address < size_ && size <= size_ - address;
        return inside && IsAccessible(address, size, needed) ? base_ + address : nullptr;
    }

    template <class T>
    [[nodiscard]] std::optional<T> Read(u64 address) const {
        static_assert(std::is_trivially_copyable_v<T>);
        const u8* const from = Access(address, sizeof(T), MemoryPermission::Read);
        if (!from) {
            return std::nullopt;
        }
        T value;
        std::memcpy(&value, from, sizeof(T));
        return value;
    }

    template <class T>
    [[nodiscard]] bool Write(u64 address, const T& value) const {
        static_assert(std::is_trivially_copyable_v<T>);
        u8* const to = Access(address, sizeof(T), MemoryPermission::Write);
        if (to) {
            std::memcpy(to, &value, sizeof(T));
        }
        return to != nullptr;
    }

    // The block of equal pages around the address, as svcQueryMemory sees it.
    virtual MemoryInfo Query(u64 address) const = 0;

protected:
    AddressSpace(u8* base, u64 size) : base_(base), size_(size) {}

private:
    // The range is not empty and lies inside Size().
    virtual bool IsAccessible(u64 address, u64 size, MemoryPermission needed) const = 0;

    u8* const base_;
    const u64 size_;
};

// ---------------------------------------------------------------- processes

enum class LimitableResource : u32 { PhysicalMemory, Threads, Events, TransferMemories, Sessions };
inline constexpr std::size_t kLimitableResourceCount = 5;

class ResourceLimit final : public KObject {
public:
    static constexpr ObjectType kType = ObjectType::ResourceLimit;

    ResourceLimit() : KObject(kType) {}

    // False when it would pass the limit, and then nothing is reserved.
    [[nodiscard]] bool Reserve(LimitableResource which, i64 amount);
    void Release(LimitableResource which, i64 amount);

    i64 Limit(LimitableResource which) const;
    i64 Current(LimitableResource which) const;
    i64 Peak(LimitableResource which) const;
    // False for a limit below what is in use.
    [[nodiscard]] bool SetLimit(LimitableResource which, i64 limit);

private:
    struct Count {
        i64 limit = 0;
        i64 current = 0;
        i64 peak = 0;
    };

    Count Read(LimitableResource which) const;

    mutable std::mutex mutex_;
    std::array<Count, kLimitableResourceCount> counts_{};
};

struct ProcessInfo {
    u64 id = 0;
    u64 program_id = 0;
    std::string name;
    Platform platform = Platform::Switch;
    bool is_64bit = true;
    u32 handle_capacity = HandleTable::kMaxHandles;
};

// One guest program. There can be several, so nothing outside one may assume "the" process.
class Process final : public Waitable {
public:
    static constexpr ObjectType kType = ObjectType::Process;

    Process(ProcessInfo info, std::unique_ptr<AddressSpace> memory, Ref<ResourceLimit> limits);

    const ProcessInfo& Info() const { return info_; }
    AddressSpace& Memory() const { return *memory_; }
    HandleTable& Handles() { return handles_; }
    ResourceLimit& Limits() const { return *limits_; }

    // The loader attaches the CPU's side once, before the first thread runs.
    void AttachCpu(std::shared_ptr<cpu::Process> cpu);
    cpu::Process& Cpu() const;

    // Signaled when its state changes, until svcResetSignal.
    bool IsSignaled() const override { return state_changed_.load(std::memory_order_acquire); }
    void SignalStateChange();
    bool ResetSignal() { return state_changed_.exchange(false, std::memory_order_acq_rel); }

private:
    const ProcessInfo info_;
    const std::unique_ptr<AddressSpace> memory_;
    const Ref<ResourceLimit> limits_;
    HandleTable handles_;
    std::shared_ptr<cpu::Process> cpu_;
    std::atomic<bool> state_changed_{false};
};

// ---------------------------------------------------------------- threads

using Clock = std::chrono::steady_clock;
using Deadline = Clock::time_point;
inline constexpr Deadline kNoDeadline = Deadline::max();

class CoreSet;

// As created. The scheduler keeps the current core and affinity.
struct ThreadInfo {
    u64 id = 0;
    u64 tls_address = 0;
    i32 priority = 44;  // 0 is the highest, 63 the lowest
    i32 ideal_core = 0; // -1 for none
    u64 affinity_mask = 1;
};

// A guest thread, which runs on a host thread of its own. libs/os/kernel/sched derives the real one.
class Thread : public Waitable {
public:
    static constexpr ObjectType kType = ObjectType::Thread;

    const ThreadInfo& Info() const { return info_; }
    Process& Owner() const { return *owner_; }
    CoreSet& Cores() const { return cores_; }

    // As scheduled now: the thread's own, or that of a more urgent one that waits for its lock.
    i32 Priority() const { return priority_.load(std::memory_order_relaxed); }

    // An object of its process, with kCurrentThread and kCurrentProcess understood.
    template <class T>
    Ref<T> Find(Handle handle) {
        if (handle == kCurrentThread) {
            return Cast<T>(Ref<KObject>{this});
        }
        if (handle == kCurrentProcess) {
            return Cast<T>(Ref<KObject>{owner_.Get()});
        }
        return owner_->Handles().Find<T>(handle);
    }

    // The scheduler attaches the CPU's side once, before the thread runs.
    void AttachCpu(std::shared_ptr<cpu::Thread> cpu);
    cpu::Thread& Cpu() const;

    // Signaled for good once it has exited.
    bool IsSignaled() const override { return exited_.load(std::memory_order_acquire); }

protected:
    Thread(Ref<Process> owner, CoreSet& cores, const ThreadInfo& info);

    void SetPriority(i32 priority) { priority_.store(priority, std::memory_order_relaxed); }
    void SignalExit();

private:
    const ThreadInfo info_;
    const Ref<Process> owner_;
    CoreSet& cores_;
    std::atomic<i32> priority_;
    std::shared_ptr<cpu::Thread> cpu_;
    std::atomic<bool> exited_{false};
};

enum class YieldType : i64 { WithoutCoreMigration = 0, WithCoreMigration = -1, ToAnyThread = -2 };

// Only CoreSet decides which guest thread runs. Guest code runs only on a thread that has a core.
class CoreSet {
public:
    virtual ~CoreSet() = default;

    // Waits for a core that the thread may use. Does nothing when it has one. Call it with no lock held, as
    // the last step before the thread goes back to guest code.
    virtual void Acquire(Thread& self) = 0;

    // Gives up the core, before anything that may block the host thread. Does nothing without one.
    virtual void Release(Thread& self) = 0;

    virtual void Yield(Thread& self, YieldType type) = 0;

    // Gives up the core, unlocks and sleeps, as one step. Ends with the result of Wake(), or with kTimedOut.
    // The lock is held again on return, and the core is not.
    [[nodiscard]] virtual Result Block(Thread& self, std::unique_lock<std::mutex>& lock,
                                       Deadline deadline) = 0;

    // Ends the thread's Block(). The caller holds the lock that the thread blocked with, and has just seen in
    // the state it guards that the thread is waiting. So a wait gets one Wake at most, and none comes late.
    virtual void Wake(Thread& thread, Result result) = 0;

    // After a change to a thread's priority, ideal core or affinity.
    virtual void Reschedule(Thread& thread) = 0;
};

// ---------------------------------------------------------------- memory objects

// Memory that a service and its clients both map. libs/os/kernel/memory makes them.
class SharedMemory : public KObject {
public:
    static constexpr ObjectType kType = ObjectType::SharedMemory;

    // The service's view, good for as long as the object.
    virtual std::span<u8> Bytes() const = 0;

protected:
    SharedMemory() : KObject(kType) {}
};

// A range of its owner's memory, lent to a service.
class TransferMemory final : public KObject {
public:
    static constexpr ObjectType kType = ObjectType::TransferMemory;

    TransferMemory(Ref<Process> owner, u64 address, u64 size, MemoryPermission owner_permission)
        : KObject(kType), owner_(std::move(owner)), address_(address), size_(size),
          permission_(owner_permission) {}

    Process& Owner() const { return *owner_; }
    u64 Address() const { return address_; }
    u64 Size() const { return size_; }
    // What the owner may still do with the range while it is lent.
    MemoryPermission OwnerPermission() const { return permission_; }

private:
    const Ref<Process> owner_;
    const u64 address_;
    const u64 size_;
    const MemoryPermission permission_;
};

} // namespace lichii::os
