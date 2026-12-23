#pragma once

#include <condition_variable>
#include <functional>
#include <list>
#include <stop_token>
#include <thread>

#include "cpu/cpu.hpp"
#include "host/thread/thread.hpp"
#include "os/kernel/types.hpp"

namespace lichii::os {

enum class CoreMode { Automatic, Ordered, Host };
enum class SafePoint { Branch, SvcExit };

struct Scheduling {
    Platform platform = Platform::Switch;
    CoreMode mode = CoreMode::Ordered;
    u64 core_mask = 7;
    std::size_t stack_bytes = cpu::kHostStackSize;
    std::chrono::microseconds spin{20};
    unsigned host_capacity = std::thread::hardware_concurrency();
    std::vector<unsigned> host_cpus{};
    std::function<void(std::span<const unsigned>)> bind{};
};

class Synchronization;

class GuestThread final : public Thread {
public:
    ~GuestThread() override;
    bool PollRequested() const { return poll_.load(std::memory_order_acquire); }
    void BindCpu(std::shared_ptr<cpu::Host> host);
    Result WriteTlsHandle(Handle handle);
    Result ClearInterrupt();

private:
    friend class Scheduler;
    friend class Synchronization;
    using Thread::AttachCpu;
    GuestThread(Ref<Process> owner, CoreSet& scheduler, const ThreadInfo& info);
    void UpdatePriority(i32 priority);

    enum class State { Created, Ready, Running, Released, Exited };
    State state_ = State::Created;
    std::thread::id host_id_;
    i32 ideal_;
    u64 mask_;
    unsigned core_;
    std::optional<unsigned> bound_;
    bool stay_ = false;
    std::atomic<bool> poll_{false};
    bool cpu_bound_ = false;
    std::atomic<bool> admitted_{false};
    std::condition_variable admission_;
    std::condition_variable_any sleep_;
    std::optional<Result> wake_;
    i32 base_priority_;
    std::mutex object_mutex_;
    bool waiting_ = false;
    u64 joining_ = 0;
    bool cancel_ = false;
    std::atomic<bool> handed_{false};
};

struct Placement {
    i32 ideal;
    u64 mask;
    unsigned core;
    bool queued;
    bool running;
};

class Scheduler final : public CoreSet {
public:
    explicit Scheduler(Scheduling options = {});
    ~Scheduler() override;

    bool Ordered() const;
    std::expected<Ref<GuestThread>, Result> Create(Ref<Process> owner, ThreadInfo info);
    Result Start(GuestThread& thread, std::function<void(GuestThread&)> entry);
    bool Poll(GuestThread& self, SafePoint point = SafePoint::Branch);
    void LendForFault(GuestThread& self);
    bool Pause(Deadline deadline);
    void Resume();
    void Stop();
    void Reap();
    void Join();
    Placement Inspect(GuestThread& thread);
    Result SetAffinity(GuestThread& thread, i32 ideal, u64 mask);
    bool AnotherThreadRunning(Thread& client) const;
    void Acquire(Thread& self) override;
    void Release(Thread& self) override;
    void Yield(Thread& self, YieldType type) override;
    Result Block(Thread& self, std::unique_lock<std::mutex>& lock, Deadline deadline) override;
    void Wake(Thread& thread, Result result) override;
    void Reschedule(Thread& thread) override;

private:
    struct Worker {
        Ref<GuestThread> guest;
        std::unique_ptr<host::Thread> host;
    };

    Result Validate(i32 ideal, u64 mask) const;
    void Queue(GuestThread& thread);
    void Admit(GuestThread& thread, unsigned core);
    void Drop(GuestThread& thread);
    void Dispatch();
    GuestThread* Best(unsigned core, bool migrate) const;
    std::optional<unsigned> Idle(u64 mask) const;
    void Await(GuestThread& thread, std::unique_lock<std::mutex>& lock);

    const Scheduling options_;
    mutable std::mutex mutex_;
    std::stop_source stop_;
    std::condition_variable paused_;
    bool holding_ = false;
    bool joining_ = false;
    std::list<Worker> workers_;
    std::array<GuestThread*, 6> owners_{};
    std::vector<GuestThread*> ready_;
    std::vector<GuestThread*> running_;
};

} // namespace lichii::os
