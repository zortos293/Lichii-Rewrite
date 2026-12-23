#include "os/kernel/object.hpp"

#include <algorithm>

namespace lichii::os {

void Waitable::AddWaiter(Waiter& waiter) {
    const std::scoped_lock lock{mutex_};
    waiters_.push_back(&waiter);
}

void Waitable::RemoveWaiter(Waiter& waiter) {
    const std::scoped_lock lock{mutex_};
    if (const auto found = std::ranges::find(waiters_, &waiter); found != waiters_.end()) {
        waiters_.erase(found);
    }
}

void Waitable::NotifyWaiters() {
    const std::scoped_lock lock{mutex_};
    for (Waiter* const waiter : waiters_) {
        waiter->OnSignal(*this);
    }
}

void Event::Signal() {
    if (!signaled_.exchange(true, std::memory_order_acq_rel)) {
        NotifyWaiters();
    }
}

} // namespace lichii::os
