// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors

#include "os/kernel/sched/scheduler.hpp"

#include <algorithm>
#include <bit>
#include <system_error>

#include "base/log.hpp"
#include "os/kernel/kernel.results.hpp"
#include "os/kernel/memory/memory.hpp"

namespace lichii::os {
namespace {

using namespace result::svc;

constexpr u64 Bit(std::size_t core) {
    return u64{1} << core;
}

unsigned First(u64 mask) {
    return static_cast<unsigned>(std::countr_zero(mask));
}

template <class T>
Result WriteTls(GuestThread& thread, u64 offset, T value) {
    memory::Pins pins{thread.Owner().Memory()};
    const auto base = thread.Info().tls_address;
    if (base && base + offset >= base) {
        if (auto* word = pins.Word<T>(base + offset, MemoryPermission::ReadWrite)) {
            std::atomic_ref{*word}.store(value);
            return kSuccess;
        }
    }
    return kInvalidCurrentMemory;
}

bool PreemptionDisabled(GuestThread& thread) {
    const auto base = thread.Info().tls_address;
    if (!base || base + 0x100 < base) {
        return false;
    }
    memory::Pins pins{thread.Owner().Memory()};
    auto* count = pins.Word<u16>(base + 0x100, MemoryPermission::Read);
    return count && std::atomic_ref{*count}.load() != 0;
}

} // namespace

GuestThread::GuestThread(Ref<Process> owner, CoreSet& scheduler, const ThreadInfo& info)
    : Thread(std::move(owner), scheduler, info), ideal_(info.ideal_core), mask_(info.affinity_mask),
      core_(ideal_ < 0 ? First(mask_) : static_cast<unsigned>(ideal_)), base_priority_(info.priority) {}

GuestThread::~GuestThread() {
    if (!IsSignaled()) {
        Owner().Limits().Release(LimitableResource::Threads, 1);
    }
}

void GuestThread::BindCpu(std::shared_ptr<cpu::Host> host) {
    LICHII_ASSERT(host && state_ == State::Created);
    struct Binding {
        std::shared_ptr<cpu::Host> host;
        std::unique_ptr<cpu::Thread> cpu;
    };
    auto binding = std::make_shared<Binding>(host, Owner().Cpu().NewThread(*host));
    AttachCpu(std::shared_ptr<cpu::Thread>{binding, binding->cpu.get()});
    cpu_bound_ = true;
}

Result GuestThread::WriteTlsHandle(Handle handle) {
    return WriteTls(*this, 0x110, handle.value);
}

Result GuestThread::ClearInterrupt() {
    return WriteTls(*this, 0x102, u16{0});
}

void GuestThread::UpdatePriority(i32 priority) {
    if (priority != Priority()) {
        SetPriority(priority);
        Cores().Reschedule(*this);
    }
}

Scheduler::Scheduler(Scheduling options) : options_(std::move(options)) {
    LICHII_ASSERT(options_.core_mask && options_.core_mask < Bit(owners_.size()));
}

Scheduler::~Scheduler() {
    Stop();
    Join();
}

bool Scheduler::Ordered() const {
    return options_.mode == CoreMode::Ordered ||
           (options_.mode == CoreMode::Automatic && options_.platform == Platform::Switch);
}

Result Scheduler::Validate(i32 ideal, u64 mask) const {
    if (!mask || (mask & ~options_.core_mask)) {
        return kInvalidCoreId;
    }
    if (ideal != -1 && (ideal < 0 || ideal >= 6 || !(mask & Bit(static_cast<unsigned>(ideal))))) {
        return kInvalidCombination;
    }
    return kSuccess;
}

std::expected<Ref<GuestThread>, Result> Scheduler::Create(Ref<Process> owner, ThreadInfo info) {
    if (const auto result = Validate(info.ideal_core, info.affinity_mask); !result.Ok()) {
        return std::unexpected{result};
    }
    if (info.priority < 0 || info.priority > 63) {
        return std::unexpected{kInvalidPriority};
    }
    Reap();
    if (!owner->Limits().Reserve(LimitableResource::Threads, 1)) {
        return std::unexpected{kLimitReached};
    }
    try {
        return Ref<GuestThread>{new GuestThread(owner, *this, info)};
    } catch (const std::bad_alloc&) {
        owner->Limits().Release(LimitableResource::Threads, 1);
        return std::unexpected{kOutOfResource};
    }
}

Result Scheduler::Start(GuestThread& thread, std::function<void(GuestThread&)> entry) {
    std::unique_lock lock{mutex_};
    if (&thread.Cores() != this || thread.state_ != GuestThread::State::Created || joining_ ||
        stop_.stop_requested() || !entry) {
        return kInvalidState;
    }
    auto& worker = workers_.emplace_back(Ref<GuestThread>{&thread}, nullptr);
    try {
        worker.host =
            std::make_unique<host::Thread>(options_.stack_bytes, [this, &thread, run = std::move(entry)] {
                Acquire(thread);
                if (!stop_.stop_requested()) {
                    run(thread);
                }
                Release(thread);
                thread.Owner().Limits().Release(LimitableResource::Threads, 1);
                thread.SignalExit();
                const std::scoped_lock finish{mutex_};
                thread.state_ = GuestThread::State::Exited;
            });
    } catch (const std::system_error& error) {
        workers_.pop_back();
        lock.unlock();
        Log(LogLevel::Error, "kernel", "Thread {}: could not start with a {} byte stack: {}",
            thread.Info().id, options_.stack_bytes, error.what());
        return kOutOfResource;
    }
    Queue(thread);
    Dispatch();
    return kSuccess;
}

void Scheduler::Reap() {
    std::list<Worker> finished;
    const std::scoped_lock lock{mutex_};
    for (auto it = workers_.begin(); it != workers_.end();) {
        auto worker = it++;
        if (worker->guest->state_ == GuestThread::State::Exited) {
            finished.splice(finished.end(), workers_, worker);
        }
    }
}

void Scheduler::Join() {
    std::list<Worker> joining;
    const std::scoped_lock lock{mutex_};
    joining_ = true;
    joining.splice(joining.end(), workers_);
}

void Scheduler::Stop() {
    stop_.request_stop();
    const std::scoped_lock lock{mutex_};
    holding_ = false;
    Dispatch();
}

bool Scheduler::Pause(Deadline deadline) {
    std::unique_lock lock{mutex_};
    if (holding_ || stop_.stop_requested()) {
        return false;
    }
    holding_ = true;
    Dispatch();
    if (!paused_.wait_until(lock, deadline, [&] { return running_.empty() || !holding_; })) {
        holding_ = false;
        Dispatch();
    }
    return holding_;
}

void Scheduler::Resume() {
    const std::scoped_lock lock{mutex_};
    holding_ = false;
    Dispatch();
}

Placement Scheduler::Inspect(GuestThread& thread) {
    const std::scoped_lock lock{mutex_};
    return {thread.ideal_, thread.mask_, thread.core_, thread.state_ == GuestThread::State::Ready,
            thread.state_ == GuestThread::State::Running};
}

Result Scheduler::SetAffinity(GuestThread& thread, i32 ideal, u64 mask) {
    if (const auto result = Validate(ideal, mask); !result.Ok()) {
        return result;
    }
    const std::scoped_lock lock{mutex_};
    thread.ideal_ = ideal;
    thread.mask_ = mask;
    if (thread.state_ != GuestThread::State::Running && !(mask & Bit(thread.core_))) {
        thread.core_ = ideal < 0 ? First(mask) : static_cast<unsigned>(ideal);
    }
    Dispatch();
    return kSuccess;
}

void Scheduler::Queue(GuestThread& thread) {
    if (!(thread.mask_ & Bit(thread.core_))) {
        thread.core_ = thread.ideal_ < 0 ? First(thread.mask_) : static_cast<unsigned>(thread.ideal_);
    }
    thread.state_ = GuestThread::State::Ready;
    ready_.push_back(&thread);
}

void Scheduler::Admit(GuestThread& thread, unsigned core) {
    std::erase(ready_, &thread);
    running_.push_back(&thread);
    thread.state_ = GuestThread::State::Running;
    thread.stay_ = false;
    thread.core_ = core;
    if (Ordered()) {
        owners_[core] = &thread;
    }
    thread.admitted_.store(true, std::memory_order_release);
    thread.admission_.notify_one();
}

void Scheduler::Drop(GuestThread& thread) {
    if (thread.state_ == GuestThread::State::Running) {
        std::erase(running_, &thread);
        if (Ordered()) {
            owners_[thread.core_] = nullptr;
        }
        thread.admitted_ = false;
        thread.poll_ = false;
        thread.state_ = GuestThread::State::Released;
    }
}

GuestThread* Scheduler::Best(unsigned core, bool migrate) const {
    GuestThread* best = nullptr;
    for (auto* waiter : ready_) {
        if (migrate) {
            const auto* holder = owners_[waiter->core_];
            if (!holder || waiter->stay_ || waiter->core_ == core || !(waiter->mask_ & Bit(core)) ||
                waiter->Priority() < holder->Priority() || holder->Priority() < 2) {
                continue;
            }
        } else if (waiter->core_ != core) {
            continue;
        }
        if (!best || waiter->Priority() < best->Priority()) {
            best = waiter;
        }
    }
    return best;
}

std::optional<unsigned> Scheduler::Idle(u64 mask) const {
    for (unsigned core = 0; core < owners_.size(); ++core) {
        if (!owners_[core] && (mask & Bit(core))) {
            return core;
        }
    }
    return {};
}

void Scheduler::Dispatch() {
    if (!holding_) {
        if (!Ordered()) {
            while (!ready_.empty()) {
                Admit(*ready_.front(), ready_.front()->core_);
            }
        }
        for (bool migrate : {false, true}) {
            for (unsigned core = 0; core < owners_.size() && !ready_.empty(); ++core) {
                if (!owners_[core]) {
                    if (auto* next = Best(core, migrate)) {
                        Admit(*next, core);
                    }
                }
            }
        }
    }
    for (auto* thread : running_) {
        const auto* waiting = Best(thread->core_, false);
        const bool request = holding_ || stop_.stop_requested() || !(thread->mask_ & Bit(thread->core_)) ||
                             (waiting && (waiting->Priority() < thread->Priority() || Idle(thread->mask_)));
        if (thread->poll_.exchange(request) != request && request && thread->cpu_bound_) {
            thread->Cpu().RequestPoll();
        }
    }
    if (!holding_ || running_.empty()) {
        paused_.notify_all();
    }
}

void Scheduler::Await(GuestThread& thread, std::unique_lock<std::mutex>& lock) {
    if (!thread.admitted_ && !holding_ && options_.spin.count() > 0 &&
        running_.size() + ready_.size() <= options_.host_capacity) {
        lock.unlock();
        const auto end = Clock::now() + options_.spin;
        while (!thread.admitted_.load(std::memory_order_acquire) && Clock::now() < end) {
        }
        lock.lock();
    }
    thread.admission_.wait(lock, [&] { return thread.admitted_.load(); });
    thread.host_id_ = std::this_thread::get_id();
    thread.handed_ = false;
    const auto core = thread.core_;
    lock.unlock();
    const auto count = static_cast<std::size_t>(std::popcount(options_.core_mask));
    if (Ordered() && thread.bound_ != core && options_.bind && options_.host_cpus.size() >= count) {
        std::vector<unsigned> share;
        const auto first = static_cast<std::size_t>(std::popcount(options_.core_mask & (Bit(core) - 1)));
        for (auto i = first; i < options_.host_cpus.size(); i += count) {
            share.push_back(options_.host_cpus[i]);
        }
        options_.bind(share);
        thread.bound_ = core;
    }
}

void Scheduler::Acquire(Thread& self) {
    auto& thread = static_cast<GuestThread&>(self);
    std::unique_lock lock{mutex_};
    LICHII_ASSERT(thread.state_ != GuestThread::State::Created &&
                  thread.state_ != GuestThread::State::Exited);
    if (thread.state_ == GuestThread::State::Released) {
        Queue(thread);
        Dispatch();
    }
    Await(thread, lock);
}

void Scheduler::Release(Thread& self) {
    const std::scoped_lock lock{mutex_};
    Drop(static_cast<GuestThread&>(self));
    Dispatch();
}

void Scheduler::Reschedule(Thread&) {
    const std::scoped_lock lock{mutex_};
    Dispatch();
}

void Scheduler::LendForFault(GuestThread& self) {
    const std::scoped_lock lock{mutex_};
    if (!Ordered() || self.state_ != GuestThread::State::Running ||
        self.host_id_ != std::this_thread::get_id()) {
        return;
    }
    if (PreemptionDisabled(self)) {
        return;
    }
    Drop(self);
    self.poll_ = true;
    if (self.cpu_bound_) {
        self.Cpu().RequestPoll();
    }
    Dispatch();
}

bool Scheduler::Poll(GuestThread& self, SafePoint point) {
    std::unique_lock lock{mutex_};
    if (stop_.stop_requested()) {
        return false;
    }
    if (self.poll_ || self.state_ == GuestThread::State::Released) {
        const auto* next = Best(self.core_, false);
        if (point == SafePoint::Branch && !holding_ && self.admitted_ && (self.mask_ & Bit(self.core_)) &&
            next && next->Priority() < self.Priority() && PreemptionDisabled(self)) {
            if (!WriteTls(self, 0x102, u16{1}).Ok()) {
                return false;
            }
            if (self.cpu_bound_) {
                self.Cpu().RequestPoll();
            }
            return true;
        }
        const bool switching = self.admitted_;
        Drop(self);
        Dispatch();
        Queue(self);
        if (auto idle = Idle(self.mask_);
            switching && Ordered() && !holding_ && idle && owners_[self.core_]) {
            Admit(self, *idle);
        }
        Dispatch();
        Await(self, lock);
    }
    return !stop_.stop_requested();
}

void Scheduler::Yield(Thread& self, YieldType type) {
    auto& thread = static_cast<GuestThread&>(self);
    if (!Ordered()) {
        std::this_thread::yield();
        return;
    }
    std::unique_lock lock{mutex_};
    if (thread.state_ != GuestThread::State::Running || holding_) {
        return;
    }
    const auto core = thread.core_;
    const bool migrate = type != YieldType::WithoutCoreMigration;
    auto* next = Best(core, false);
    if (!next && migrate) {
        next = Best(core, true);
        if (next && next->Priority() > thread.Priority()) {
            return;
        }
    }
    if (!next || (!migrate && next->Priority() > thread.Priority())) {
        return;
    }
    Drop(thread);
    Admit(*next, core);
    Queue(thread);
    thread.stay_ = !migrate;
    if (const auto idle = Idle(thread.mask_); migrate && idle) {
        Admit(thread, *idle);
    }
    Dispatch();
    Await(thread, lock);
}

Result Scheduler::Block(Thread& self, std::unique_lock<std::mutex>& lock, Deadline deadline) {
    auto& thread = static_cast<GuestThread&>(self);
    Release(self);
    const auto woken = [&] { return thread.wake_.has_value(); };
    if (deadline == kNoDeadline) {
        thread.sleep_.wait(lock, stop_.get_token(), woken);
    } else {
        thread.sleep_.wait_until(lock, stop_.get_token(), deadline, woken);
    }
    return std::exchange(thread.wake_, {}).value_or(stop_.stop_requested() ? kCancelled : kTimedOut);
}

void Scheduler::Wake(Thread& thread, Result result) {
    auto& guest = static_cast<GuestThread&>(thread);
    guest.wake_ = result;
    guest.sleep_.notify_one();
}

bool Scheduler::AnotherThreadRunning(Thread& client) const {
    auto& thread = static_cast<GuestThread&>(client);
    const std::scoped_lock lock{mutex_};
    const auto* running = owners_[thread.core_];
    return running && running != &client;
}

} // namespace lichii::os
