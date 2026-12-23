// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-FileCopyrightText: Copyright 2023 yuzu Emulator Project
// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project
#include "os/svc/kernel.hpp"

#include "base/log.hpp"

namespace lichii::os::svc {
using namespace result::svc;
using result::svc::kInvalidHandle;
namespace {

class ReservedEvent final : public Event {
public:
    explicit ReservedEvent(ResourceLimit& limits) : limits_(&limits) {}
    ~ReservedEvent() override { limits_->Release(LimitableResource::Events, 1); }

private:
    const Ref<ResourceLimit> limits_;
};

class WritableEvent final : public KObject {
public:
    static constexpr ObjectType kType = ObjectType::WritableEvent;
    explicit WritableEvent(Ref<Event> event) : KObject(kType), read(std::move(event)) {}
    const Ref<Event> read;
};

Deadline Timeout(i64 ns) {
    if (!ns) {
        return {};
    }
    const auto now = Clock::now();
    const auto duration = std::chrono::nanoseconds{ns};
    return ns < 0 || duration >= kNoDeadline - now ? kNoDeadline : now + duration;
}

} // namespace

void Host::ExitProcess(Thread&) {
    kernel_.Stop();
}

void Host::ExitThread(Thread&) {
    exiting_ = true;
}

void Host::Break(Thread&, u32 reason, u64 argument, u64 size) {
    Log(LogLevel::Error, "svc", "Break {:#x}, argument {:#x}, size {:#x}", reason, argument, size);
    if (!(reason & (1u << 31))) {
        kernel_.Stop(
            cpu::Exception{cpu::Exception::Kind::Breakpoint, cpu::Access::Execute, reason, argument});
    }
}

Ref<GuestThread> Host::FindThread(Handle handle) {
    auto object = self_.Find<Thread>(handle);
    auto* guest = dynamic_cast<GuestThread*>(object.Get());
    return guest && &guest->Cores() == &kernel_.scheduler ? Ref<GuestThread>{guest} : nullptr;
}

Result Host::CreateThread(Thread&, Handle& handle, u64 entry, u64 arg, u64 stack, i32 priority, i32 core) {
    cpu::Registers child{.sp = stack, .pc = entry};
    child.x[0] = arg;
    return kernel_.Create(handle, child, priority, core == -2 ? kernel_.default_core : core, false);
}

Result Host::StartThread(Thread&, Handle handle) {
    return kernel_.Start(handle);
}

void Host::SleepThread(Thread&, i64 ns) {
    if (ns > 0) {
        std::mutex mutex;
        std::unique_lock lock{mutex};
        static_cast<void>(kernel_.scheduler.Block(self_, lock, Timeout(ns)));
    } else if (ns >= -2) {
        kernel_.scheduler.Yield(self_, static_cast<YieldType>(ns));
    }
}

Result Host::GetThreadPriority(Thread&, i32& priority, Handle handle) {
    auto thread = FindThread(handle);
    if (!thread) {
        return kInvalidHandle;
    }
    priority = thread->Priority();
    return kSuccess;
}

Result Host::SetThreadPriority(Thread&, Handle handle, i32 priority) {
    auto thread = FindThread(handle);
    return thread ? kernel_.sync.SetPriority(*thread, priority) : kInvalidHandle;
}

Result Host::GetThreadCoreMask(Thread&, i32& core, u64& mask, Handle handle) {
    auto thread = FindThread(handle);
    if (!thread) {
        return kInvalidHandle;
    }
    const auto placement = kernel_.scheduler.Inspect(*thread);
    core = placement.ideal;
    mask = placement.mask;
    return kSuccess;
}

Result Host::SetThreadCoreMask(Thread&, Handle handle, i32 core, u64 mask) {
    auto thread = FindThread(handle);
    if (!thread) {
        return kInvalidHandle;
    }
    if (core == -2) {
        core = kernel_.default_core;
        mask = u64{1} << core;
    } else if (core == -3) {
        core = kernel_.scheduler.Inspect(*thread).ideal;
    }
    return mask ? kernel_.scheduler.SetAffinity(*thread, core, mask) : kInvalidCombination;
}

i32 Host::GetCurrentProcessorNumber(Thread&) {
    return static_cast<i32>(kernel_.scheduler.Inspect(self_).core);
}

i64 Host::GetSystemTick(Thread&) {
    return static_cast<i64>(Ticks());
}

void Host::SynchronizePreemptionState(Thread&) {
    if (!self_.ClearInterrupt().Ok()) {
        kernel_.Stop();
    }
}

Result Host::GetProcessId(Thread&, u64& id, Handle handle) {
    if (auto process = self_.Find<Process>(handle)) {
        id = process->Info().id;
    } else if (auto thread = self_.Find<Thread>(handle)) {
        id = thread->Owner().Info().id;
    } else {
        return kInvalidHandle;
    }
    return kSuccess;
}

Result Host::GetThreadId(Thread&, u64& id, Handle handle) {
    auto thread = self_.Find<Thread>(handle);
    if (!thread) {
        return kInvalidHandle;
    }
    id = thread->Info().id;
    return kSuccess;
}

Result Host::CreateEvent(Thread&, Handle& write, Handle& read) {
    auto& limits = self_.Owner().Limits();
    if (!limits.Reserve(LimitableResource::Events, 1)) {
        return kLimitReached;
    }
    Ref<Event> event;
    Ref<WritableEvent> writable;
    try {
        event = MakeRef<ReservedEvent>(limits);
        writable = MakeRef<WritableEvent>(event);
    } catch (const std::bad_alloc&) {
        if (!event) {
            limits.Release(LimitableResource::Events, 1);
        }
        return kOutOfResource;
    }
    auto& handles = self_.Owner().Handles();
    auto writer = handles.Add(std::move(writable));
    if (!writer) {
        return writer.error();
    }
    auto reader = handles.Add(event);
    if (!reader) {
        handles.Close(*writer);
        return reader.error();
    }
    write = *writer;
    read = *reader;
    return kSuccess;
}

Result Host::SignalEvent(Thread&, Handle handle) {
    auto event = self_.Find<WritableEvent>(handle);
    if (!event) {
        return kInvalidHandle;
    }
    event->read->Signal();
    return kSuccess;
}

Result Host::ClearEvent(Thread&, Handle handle) {
    if (auto writer = self_.Find<WritableEvent>(handle)) {
        writer->read->Clear();
    } else if (auto event = self_.Find<Event>(handle)) {
        event->Clear();
    } else {
        return kInvalidHandle;
    }
    return kSuccess;
}

Result Host::ResetSignal(Thread&, Handle handle) {
    if (auto event = self_.Find<Event>(handle)) {
        return event->Reset() ? kSuccess : kInvalidState;
    }
    if (auto process = self_.Find<Process>(handle)) {
        return process->ResetSignal() ? kSuccess : kInvalidState;
    }
    return kInvalidHandle;
}

Result Host::CloseHandle(Thread&, Handle handle) {
    return self_.Owner().Handles().Close(handle) ? kSuccess : kInvalidHandle;
}

Result Host::WaitSynchronization(Thread&, i32& index, u64 handles, i32 count, i64 ns) {
    const auto result = Synchronization::Wait(self_, handles, static_cast<u32>(count), Timeout(ns));
    index = result.index;
    return result.result;
}

Result Host::CancelSynchronization(Thread&, Handle handle) {
    auto thread = FindThread(handle);
    if (!thread) {
        return kInvalidHandle;
    }
    Synchronization::Cancel(*thread);
    return kSuccess;
}

Result Host::ArbitrateLock(Thread&, Handle owner, u64 address, u32 tag) {
    return kernel_.sync.Lock(self_, owner, address, Handle{tag});
}

Result Host::ArbitrateUnlock(Thread&, u64 address) {
    return kernel_.sync.Unlock(address);
}

Result Host::WaitProcessWideKeyAtomic(Thread&, u64 address, u64 key, u32 tag, i64 ns) {
    return kernel_.sync.WaitCondition(self_, address, key, Handle{tag}, Timeout(ns));
}

void Host::SignalProcessWideKey(Thread&, u64 key, i32 count) {
    kernel_.sync.SignalCondition(key, count);
}

Result Host::WaitForAddress(Thread&, u64 address, ArbitrationType type, i32 value, i64 ns) {
    return kernel_.sync.WaitAddress(self_, address, static_cast<Arbitration>(type), value, Timeout(ns));
}

Result Host::SignalToAddress(Thread&, u64 address, SignalType type, i32 value, i32 count) {
    return kernel_.sync.SignalAddress(address, static_cast<Signal>(type), value, count);
}

Result Host::ConnectToNamedPort(Thread&, Handle& handle, u64 address) {
    memory::Pins pins{self_.Owner().Memory()};
    std::array<char, 12> name;
    for (std::size_t i = 0; i < name.size(); ++i) {
        const auto* byte = pins.Access(address + i, 1, MemoryPermission::Read);
        if (!byte) {
            return kInvalidPointer;
        }
        name[i] = static_cast<char>(*byte);
        if (!name[i]) {
            if (!i) {
                return kOutOfRange;
            }
            auto root = kernel_.registry->Open({name.data(), i}, self_.Owner());
            if (!root) {
                return kNotFound;
            }
            auto added = self_.Owner().Handles().Add(MakeRef<ipc::Session>(std::move(root)));
            if (!added) {
                return added.error();
            }
            handle = *added;
            return kSuccess;
        }
    }
    return kOutOfRange;
}

Result Host::Send(Handle session, std::optional<ipc::UserBuffer> buffer) {
    const std::shared_lock lock{kernel_.active_ipc};
    return kernel_.ipc.SendSyncRequest<memory::Pins>(
        self_, session, [this] { return kernel_.scheduler.AnotherThreadRunning(self_); }, buffer);
}

Result Host::SendSyncRequest(Thread&, Handle session) {
    return Send(session, {});
}

Result Host::SendSyncRequestWithUserBuffer(Thread&, u64 address, u64 size, Handle session) {
    return Send(session, ipc::UserBuffer{address, size});
}

} // namespace lichii::os::svc
