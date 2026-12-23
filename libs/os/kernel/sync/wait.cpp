// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-FileCopyrightText: Copyright 2023 yuzu Emulator Project

#include "os/kernel/sync/sync.hpp"

#include <algorithm>

#include "os/kernel/kernel.results.hpp"
#include "os/kernel/memory/memory.hpp"

namespace lichii::os {
namespace {

using namespace result::svc;
constexpr u32 kMaxWait = 64;

} // namespace

WaitResult Synchronization::Wait(GuestThread& self, u64 handles, u32 count, Deadline deadline) {
    if (count > kMaxWait) {
        return {kOutOfRange};
    }
    std::array<Handle, kMaxWait> copy;
    if (count) {
        memory::Pins pins{self.Owner().Memory()};
        const auto bytes = count * sizeof(Handle);
        const auto* data = pins.Access(handles, bytes, MemoryPermission::Read);
        if (!data) {
            return {kInvalidPointer};
        }
        std::memcpy(copy.data(), data, bytes);
    }
    return Wait(self, std::span{copy}.first(count), deadline);
}

WaitResult Synchronization::Wait(GuestThread& self, std::span<const Handle> handles, Deadline deadline) {
    if (handles.size() > kMaxWait) {
        return {kOutOfRange};
    }
    std::vector<Ref<Waitable>> objects;
    objects.reserve(handles.size());
    for (const auto handle : handles) {
        auto object = self.Owner().Handles().Find<KObject>(handle);
        auto* waitable = dynamic_cast<Waitable*>(object.Get());
        if (!waitable) {
            return {result::svc::kInvalidHandle};
        }
        objects.emplace_back(waitable);
    }

    struct Selection final : Waiter {
        explicit Selection(GuestThread& thread) : guest(thread) {}
        GuestThread& guest;
        Waitable* signaled = nullptr;

        void OnSignal(Waitable& object) override {
            const std::scoped_lock lock{guest.object_mutex_};
            if (!signaled) {
                signaled = &object;
                if (std::exchange(guest.waiting_, false)) {
                    guest.Cores().Wake(guest, kSuccess);
                }
            }
        }
    } selection{self};

    for (const auto& object : objects) {
        object->AddWaiter(selection);
    }
    WaitResult result{kSuccess};
    {
        std::unique_lock lock{self.object_mutex_};
        const auto signaled =
            std::ranges::find_if(objects, [](const auto& object) { return object->IsSignaled(); });
        if (signaled != objects.end()) {
            result.index = static_cast<i32>(signaled - objects.begin());
        } else if (!selection.signaled) {
            if (deadline == Deadline{}) {
                result.result = kTimedOut;
            } else if (std::exchange(self.cancel_, false)) {
                result.result = kCancelled;
            } else {
                if (!objects.empty() && objects.front()->Type() == ObjectType::Thread) {
                    self.joining_ = static_cast<Thread*>(objects.front().Get())->Info().id;
                }
                self.waiting_ = true;
                result.result = self.Cores().Block(self, lock, deadline);
                self.waiting_ = false;
                self.joining_ = 0;
            }
        }
        if (result.result.Ok() && result.index < 0) {
            const auto found = std::ranges::find(objects, selection.signaled, &Ref<Waitable>::Get);
            result.index = static_cast<i32>(found - objects.begin());
        }
    }
    for (const auto& object : objects) {
        object->RemoveWaiter(selection);
    }
    return result;
}

void Synchronization::Cancel(GuestThread& thread) {
    const std::scoped_lock lock{thread.object_mutex_};
    if (std::exchange(thread.waiting_, false)) {
        thread.Cores().Wake(thread, kCancelled);
    } else {
        thread.cancel_ = true;
    }
}

ObjectWait Synchronization::InspectWait(GuestThread& thread) {
    const std::scoped_lock lock{thread.object_mutex_};
    return {thread.waiting_, thread.joining_};
}

} // namespace lichii::os
