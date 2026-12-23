#pragma once

#include "os/kernel/sched/scheduler.hpp"

namespace lichii::os {

enum class Arbitration : u32 { LessThan, DecrementIfLessThan, Equal, Equal64 };
enum class Signal : u32 { Wake, IncrementIfEqual, ModifyByWaitingCountIfEqual };
enum class WaitKind { Mutex, Condition, Address };

struct WaitResult {
    Result result;
    i32 index = -1;
};

struct ObjectWait {
    bool waiting;
    u64 joining;
};

class Synchronization {
public:
    static constexpr u32 kWaiters = 1u << 30;
    explicit Synchronization(Ref<Process> process) : process_(std::move(process)) {}

    static WaitResult Wait(GuestThread& self, std::span<const Handle> handles, Deadline deadline);
    static WaitResult Wait(GuestThread& self, u64 handles, u32 count, Deadline deadline);
    static void Cancel(GuestThread& thread);
    static ObjectWait InspectWait(GuestThread& thread);

    Result SetPriority(GuestThread& thread, i32 priority);
    Result Lock(GuestThread& self, Handle owner, u64 address, Handle tag);
    Result Unlock(u64 address);
    std::expected<bool, Result> UnlockTo(u64 address, Handle tag);
    Result WaitCondition(GuestThread& self, u64 address, u64 key, Handle tag, Deadline deadline);
    void SignalCondition(u64 key, i32 count);
    Result WaitAddress(GuestThread& self, u64 address, Arbitration type, i64 value, Deadline deadline);
    Result SignalAddress(u64 address, Signal type, i32 value, i32 count);
    std::size_t Waiting(WaitKind kind, u64 address);

private:
    enum class Arrival { Normal, Late, Signaled };
    struct Pending {
        GuestThread& thread;
        WaitKind kind;
        u64 address;
        u64 key = 0;
        Handle tag{};
        Ref<GuestThread> owner{};
        Arrival arrival = Arrival::Normal;

        bool Matches(WaitKind wait, u64 at) const {
            return kind == wait && (kind == WaitKind::Condition ? key : address) == at;
        }
    };

    Result CheckAddress(u64 address, u64 width = 4) const;
    Ref<GuestThread> Owner(Handle handle) const;
    Pending* Best(WaitKind kind, u64 address);
    void Inherit(GuestThread& changed);
    Result Sleep(Pending& pending, std::unique_lock<std::mutex>& lock, Deadline deadline);
    void Complete(Pending& pending, Result result);
    std::expected<bool, Result> Handoff(u64 address, Handle tag);
    void Reacquire(Pending& pending);

    Ref<Process> process_;
    std::mutex mutex_;
    std::vector<Pending*> queue_;
};

} // namespace lichii::os
