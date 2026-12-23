#include "os/kernel/types.hpp"

#include <algorithm>

namespace lichii::os {

bool ResourceLimit::Reserve(LimitableResource which, i64 amount) {
    LICHII_ASSERT(amount >= 0);
    const std::scoped_lock lock{mutex_};
    Count& count = counts_.at(static_cast<std::size_t>(which));
    if (amount > count.limit - count.current) {
        return false;
    }
    count.current += amount;
    count.peak = std::max(count.peak, count.current);
    return true;
}

void ResourceLimit::Release(LimitableResource which, i64 amount) {
    const std::scoped_lock lock{mutex_};
    Count& count = counts_.at(static_cast<std::size_t>(which));
    LICHII_ASSERT(amount >= 0 && amount <= count.current);
    count.current -= amount;
}

ResourceLimit::Count ResourceLimit::Read(LimitableResource which) const {
    const std::scoped_lock lock{mutex_};
    return counts_.at(static_cast<std::size_t>(which));
}

i64 ResourceLimit::Limit(LimitableResource which) const {
    return Read(which).limit;
}

i64 ResourceLimit::Current(LimitableResource which) const {
    return Read(which).current;
}

i64 ResourceLimit::Peak(LimitableResource which) const {
    return Read(which).peak;
}

bool ResourceLimit::SetLimit(LimitableResource which, i64 limit) {
    const std::scoped_lock lock{mutex_};
    Count& count = counts_.at(static_cast<std::size_t>(which));
    if (limit < count.current) {
        return false;
    }
    count.limit = limit;
    count.peak = count.current;
    return true;
}

Process::Process(ProcessInfo info, std::unique_ptr<AddressSpace> memory, Ref<ResourceLimit> limits)
    : Waitable(kType), info_(std::move(info)), memory_(std::move(memory)), limits_(std::move(limits)),
      handles_(info_.handle_capacity) {
    LICHII_ASSERT(memory_ && limits_);
}

void Process::AttachCpu(std::shared_ptr<cpu::Process> cpu) {
    LICHII_ASSERT(cpu && !cpu_);
    cpu_ = std::move(cpu);
}

cpu::Process& Process::Cpu() const {
    LICHII_ASSERT(cpu_);
    return *cpu_;
}

void Process::SignalStateChange() {
    state_changed_.store(true, std::memory_order_release);
    NotifyWaiters();
}

Thread::Thread(Ref<Process> owner, CoreSet& cores, const ThreadInfo& info)
    : Waitable(kType), info_(info), owner_(std::move(owner)), cores_(cores), priority_(info.priority) {
    LICHII_ASSERT(owner_);
}

void Thread::AttachCpu(std::shared_ptr<cpu::Thread> cpu) {
    LICHII_ASSERT(cpu && !cpu_);
    cpu_ = std::move(cpu);
}

cpu::Thread& Thread::Cpu() const {
    LICHII_ASSERT(cpu_);
    return *cpu_;
}

void Thread::SignalExit() {
    exited_.store(true, std::memory_order_release);
    NotifyWaiters();
}

} // namespace lichii::os
