// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-FileCopyrightText: Copyright 2023 yuzu Emulator Project

#include "os/kernel/sync/sync.hpp"

#include <algorithm>
#include <unordered_map>

#include "os/kernel/kernel.results.hpp"
#include "os/kernel/memory/memory.hpp"

namespace lichii::os {
namespace {

using namespace result::svc;

} // namespace

Result Synchronization::CheckAddress(u64 address, u64 width) const {
    const auto size = process_->Memory().Size();
    if (address >= size || size - address < width) {
        return kInvalidCurrentMemory;
    }
    return address % width ? kInvalidAddress : kSuccess;
}

Ref<GuestThread> Synchronization::Owner(Handle handle) const {
    auto thread = process_->Handles().Find<Thread>(handle);
    auto* guest = dynamic_cast<GuestThread*>(thread.Get());
    return guest && &guest->Owner() == process_.Get() ? Ref<GuestThread>{guest} : nullptr;
}

std::size_t Synchronization::Waiting(WaitKind kind, u64 address) {
    const std::scoped_lock lock{mutex_};
    return static_cast<std::size_t>(
        std::ranges::count_if(queue_, [&](auto* pending) { return pending->Matches(kind, address); }));
}

Synchronization::Pending* Synchronization::Best(WaitKind kind, u64 address) {
    Pending* best = nullptr;
    for (auto* pending : queue_) {
        if (!pending->Matches(kind, address)) {
            continue;
        }
        if (!best || pending->thread.Priority() < best->thread.Priority() ||
            (pending->thread.Priority() == best->thread.Priority() && best->arrival == Arrival::Late &&
             pending->arrival == Arrival::Signaled)) {
            best = pending;
        }
    }
    return best;
}

void Synchronization::Inherit(GuestThread& changed) {
    std::unordered_map<GuestThread*, i32> priorities{{&changed, changed.base_priority_}};
    for (auto* pending : queue_) {
        if (pending->owner) {
            priorities.emplace(&pending->thread, pending->thread.base_priority_);
            priorities.emplace(pending->owner.Get(), pending->owner->base_priority_);
        }
    }
    bool progress;
    do {
        progress = false;
        for (auto* pending : queue_) {
            if (pending->owner) {
                auto& current = priorities.at(pending->owner.Get());
                const auto inherited = priorities.at(&pending->thread);
                if (inherited < current) {
                    current = inherited;
                    progress = true;
                }
            }
        }
    } while (progress);
    for (const auto& [thread, priority] : priorities) {
        thread->UpdatePriority(priority);
    }
}

Result Synchronization::SetPriority(GuestThread& thread, i32 priority) {
    if (priority < 0 || priority > 63) {
        return kInvalidPriority;
    }
    const std::scoped_lock lock{mutex_};
    thread.base_priority_ = priority;
    Inherit(thread);
    return kSuccess;
}

Result Synchronization::Sleep(Pending& pending, std::unique_lock<std::mutex>& lock, Deadline deadline) {
    if (deadline == Deadline{}) {
        return kTimedOut;
    }
    queue_.push_back(&pending);
    if (pending.owner) {
        Inherit(*pending.owner);
    }
    auto& thread = pending.thread;
    const auto result = thread.Cores().Block(thread, lock, deadline);
    if (std::erase(queue_, &pending) && pending.owner) {
        Inherit(*pending.owner);
    }
    return result;
}

void Synchronization::Complete(Pending& pending, Result result) {
    std::erase(queue_, &pending);
    pending.thread.Cores().Wake(pending.thread, result);
}

Result Synchronization::Lock(GuestThread& self, Handle owner, u64 address, Handle tag) {
    if (auto check = CheckAddress(address); !check.Ok()) {
        return check;
    }
    std::unique_lock lock{mutex_};
    {
        memory::Pins pins{process_->Memory()};
        auto* word = pins.Word(address, MemoryPermission::Read);
        if (!word) {
            return kInvalidCurrentMemory;
        }
        if (std::atomic_ref{*word}.load() != (owner.value | kWaiters)) {
            return kSuccess;
        }
    }
    Pending pending{self, WaitKind::Mutex, address, 0, tag, Owner(owner)};
    if (!pending.owner) {
        return result::svc::kInvalidHandle;
    }
    if (pending.owner->handed_) {
        pending.arrival = Arrival::Late;
    }
    return Sleep(pending, lock, kNoDeadline);
}

std::expected<bool, Result> Synchronization::Handoff(u64 address, Handle tag) {
    auto* next = Best(WaitKind::Mutex, address);
    bool more = false;
    if (next) {
        std::erase(queue_, next);
        for (auto* pending : queue_) {
            if (pending->Matches(WaitKind::Mutex, address) && pending->owner == next->owner) {
                pending->owner = Ref<GuestThread>{&next->thread};
                more = true;
            }
        }
        Inherit(*next->owner);
        next->thread.handed_ = true;
    }
    memory::Pins pins{process_->Memory()};
    auto* word = pins.Word(address, MemoryPermission::ReadWrite);
    if (word) {
        const u32 value = next        ? next->tag.value | (more ? kWaiters : 0)
                          : tag.value ? tag.value | kWaiters
                                      : 0;
        std::atomic_ref{*word}.store(value);
    }
    if (next) {
        next->thread.Cores().Wake(next->thread, kSuccess);
    }
    if (!word) {
        return std::unexpected{kInvalidCurrentMemory};
    }
    return !next && tag.value;
}

std::expected<bool, Result> Synchronization::UnlockTo(u64 address, Handle tag) {
    if (auto check = CheckAddress(address); !check.Ok()) {
        return std::unexpected{check};
    }
    const std::scoped_lock lock{mutex_};
    return Handoff(address, tag);
}

Result Synchronization::Unlock(u64 address) {
    const auto result = UnlockTo(address, {});
    return result ? kSuccess : result.error();
}

Result Synchronization::WaitCondition(GuestThread& self, u64 address, u64 key, Handle tag,
                                      Deadline deadline) {
    if (auto check = CheckAddress(address); !check.Ok()) {
        return check;
    }
    key &= ~u64{3};
    if (auto check = CheckAddress(key); !check.Ok()) {
        return check;
    }
    std::unique_lock lock{mutex_};
    {
        memory::Pins pins{process_->Memory()};
        if (auto* mark = pins.Word(key, MemoryPermission::ReadWrite)) {
            std::atomic_ref{*mark}.store(1);
        }
        if (auto result = Handoff(address, {}); !result) {
            return result.error();
        }
    }
    Pending pending{self, WaitKind::Condition, address, key, tag};
    return Sleep(pending, lock, deadline);
}

void Synchronization::Reacquire(Pending& pending) {
    memory::Pins pins{process_->Memory()};
    auto* word = pins.Word(pending.address, MemoryPermission::ReadWrite);
    if (!word) {
        Complete(pending, kInvalidCurrentMemory);
        return;
    }
    std::atomic_ref mutex{*word};
    auto old = mutex.load();
    while (!mutex.compare_exchange_weak(old, old ? old | kWaiters : pending.tag.value)) {
    }
    if (!old) {
        pending.thread.handed_ = true;
        Complete(pending, kSuccess);
        return;
    }
    pending.owner = Owner({old & ~kWaiters});
    if (!pending.owner) {
        Complete(pending, kInvalidState);
        return;
    }
    pending.kind = WaitKind::Mutex;
    pending.arrival = Arrival::Signaled;
    std::erase(queue_, &pending);
    queue_.push_back(&pending);
    Inherit(*pending.owner);
}

void Synchronization::SignalCondition(u64 key, i32 count) {
    key &= ~u64{3};
    const std::scoped_lock lock{mutex_};
    for (i32 n = 0; count <= 0 || n < count; ++n) {
        auto* next = Best(WaitKind::Condition, key);
        if (!next) {
            break;
        }
        Reacquire(*next);
    }
    if (!Best(WaitKind::Condition, key)) {
        memory::Pins pins{process_->Memory()};
        if (auto* mark = pins.Word(key, MemoryPermission::ReadWrite)) {
            std::atomic_ref{*mark}.store(0);
        }
    }
}

Result Synchronization::WaitAddress(GuestThread& self, u64 address, Arbitration type, i64 value,
                                    Deadline deadline) {
    if (auto check = CheckAddress(address, type == Arbitration::Equal64 ? 8 : 4); !check.Ok()) {
        return check;
    }
    if (type > Arbitration::Equal64) {
        return kInvalidEnumValue;
    }
    std::unique_lock lock{mutex_};
    {
        memory::Pins pins{process_->Memory()};
        if (type == Arbitration::Equal64) {
            auto* word = pins.Word<u64>(address, MemoryPermission::Read);
            if (!word) {
                return kInvalidCurrentMemory;
            }
            if (std::atomic_ref{*word}.load() != static_cast<u64>(value)) {
                return kInvalidState;
            }
        } else {
            const bool decrement = type == Arbitration::DecrementIfLessThan;
            auto* word = pins.Word(address, decrement ? MemoryPermission::ReadWrite : MemoryPermission::Read);
            if (!word) {
                return kInvalidCurrentMemory;
            }
            std::atomic_ref current{*word};
            auto old = current.load();
            const auto target = static_cast<i32>(value);
            if (decrement) {
                while (static_cast<i32>(old) < target && !current.compare_exchange_weak(old, old - 1)) {
                }
            }
            if (type == Arbitration::Equal ? static_cast<i32>(old) != target
                                           : static_cast<i32>(old) >= target) {
                return kInvalidState;
            }
        }
    }
    Pending pending{self, WaitKind::Address, address};
    return Sleep(pending, lock, deadline);
}

Result Synchronization::SignalAddress(u64 address, Signal type, i32 value, i32 count) {
    if (auto check = CheckAddress(address); !check.Ok()) {
        return check;
    }
    if (type > Signal::ModifyByWaitingCountIfEqual) {
        return kInvalidEnumValue;
    }
    const std::scoped_lock lock{mutex_};
    if (type != Signal::Wake) {
        memory::Pins pins{process_->Memory()};
        auto* word = pins.Word(address, MemoryPermission::ReadWrite);
        if (!word) {
            return kInvalidCurrentMemory;
        }
        auto expected = static_cast<u32>(value);
        auto update = expected + 1;
        if (type == Signal::ModifyByWaitingCountIfEqual) {
            const auto waiting = std::ranges::count_if(
                queue_, [&](auto* p) { return p->Matches(WaitKind::Address, address); });
            if (waiting) {
                update = expected - (count <= 0 ? 2u : waiting <= count ? 1u : 0u);
            }
        }
        if (!std::atomic_ref{*word}.compare_exchange_strong(expected, update)) {
            return kInvalidState;
        }
    }
    for (i32 n = 0; count <= 0 || n < count; ++n) {
        auto* next = Best(WaitKind::Address, address);
        if (!next) {
            break;
        }
        Complete(*next, kSuccess);
    }
    return kSuccess;
}

} // namespace lichii::os
