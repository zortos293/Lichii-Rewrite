#pragma once

#include <shared_mutex>

#include "os/ipc/runtime.hpp"
#include "os/kernel/kernel.results.hpp"
#include "os/kernel/memory/memory.hpp"
#include "os/kernel/sync/sync.hpp"
#include "os/svc/guest.hpp"
#include "os/svc/hos.svc.hpp"

namespace lichii::os::svc {

class Kernel final {
public:
    Kernel(Ref<Process> owner, std::shared_ptr<service::ServiceRegistry> services,
           ipc::ServiceOptions options);

    Result Create(Handle& handle, cpu::Registers initial, i32 priority, i32 core, bool main);
    Result Start(Handle handle);
    void Stop(std::optional<cpu::Exception> fault = {}, std::string error = {});

    static constexpr u64 kTlsSize = 0x200;
    static constexpr u64 kLocalSize = 0x10000;
    static constexpr std::size_t kSlots = (kLocalSize - memory::kPage) / kTlsSize;

    const std::shared_ptr<service::ServiceRegistry> registry;
    const Ref<Process> process;
    memory::Arena* const arena;
    const u64 core_mask;
    Scheduler scheduler;
    Synchronization sync;
    ipc::Runtime ipc;
    Thunks thunks;
    std::shared_mutex active_ipc;
    std::array<u64, 4> entropy{};
    i32 default_core = 0;
    u64 entry_pc = 0;
    std::mutex edits;
    std::mutex mutex;
    std::condition_variable done;
    struct UserException {
        u64 thread_id;
        cpu::Exception original;
    };
    std::optional<UserException> handling;
    std::optional<cpu::Exception> fault;
    std::string host_error;
    bool stopped = false;
    bool started = false;

private:
    std::array<std::weak_ptr<cpu::Registers>, kSlots> slots_;
    u64 next_id_ = 1;
    u32 running_ = 0;
};

class Host final : public cpu::Host, public SvcHandlers {
public:
    Host(Kernel& kernel, GuestThread& self, std::shared_ptr<cpu::Registers> entry)
        : kernel_(kernel), self_(self), entry_(std::move(entry)) {}

    cpu::Next Svc(cpu::Registers& registers, u32 number) noexcept override;
    cpu::Next Poll(cpu::Registers&) noexcept override;
    cpu::Next Raise(cpu::Registers&, const cpu::Exception& exception) noexcept override;
    u64 Ticks() noexcept override;

private:
    Kernel& kernel_;
    GuestThread& self_;
    const std::shared_ptr<cpu::Registers> entry_;
    bool exiting_ = false;
    std::optional<Result> exception_result_;

    Ref<GuestThread> FindThread(Handle handle);
    void FinishException(cpu::Registers& registers, Result result);
    Result Send(Handle session, std::optional<ipc::UserBuffer> buffer);
    Result Edit(const std::function<Result(memory::Arena&)>& change);

    void ExitProcess(Thread&) override;
    void ExitThread(Thread&) override;
    void ReturnFromException(Thread&, Result result) override;
    void Break(Thread&, u32 reason, u64 argument, u64 size) override;
    Result CreateThread(Thread&, Handle&, u64 entry, u64 arg, u64 stack, i32 priority, i32 core) override;
    Result StartThread(Thread&, Handle) override;
    void SleepThread(Thread&, i64 ns) override;
    Result GetThreadPriority(Thread&, i32&, Handle) override;
    Result SetThreadPriority(Thread&, Handle, i32 priority) override;
    Result GetThreadCoreMask(Thread&, i32&, u64&, Handle) override;
    Result SetThreadCoreMask(Thread&, Handle, i32 core, u64 mask) override;
    i32 GetCurrentProcessorNumber(Thread&) override;
    i64 GetSystemTick(Thread&) override;
    void SynchronizePreemptionState(Thread&) override;
    Result GetProcessId(Thread&, u64&, Handle) override;
    Result GetThreadId(Thread&, u64&, Handle) override;
    Result CreateEvent(Thread&, Handle& write, Handle& read) override;
    Result SignalEvent(Thread&, Handle) override;
    Result ClearEvent(Thread&, Handle) override;
    Result ResetSignal(Thread&, Handle) override;
    Result CloseHandle(Thread&, Handle) override;
    Result WaitSynchronization(Thread&, i32&, u64 handles, i32 count, i64 ns) override;
    Result CancelSynchronization(Thread&, Handle) override;
    Result ArbitrateLock(Thread&, Handle owner, u64 address, u32 tag) override;
    Result ArbitrateUnlock(Thread&, u64 address) override;
    Result WaitProcessWideKeyAtomic(Thread&, u64 address, u64 key, u32 tag, i64 ns) override;
    void SignalProcessWideKey(Thread&, u64 key, i32 count) override;
    Result WaitForAddress(Thread&, u64 address, ArbitrationType type, i32 value, i64 ns) override;
    Result SignalToAddress(Thread&, u64 address, SignalType type, i32 value, i32 count) override;
    Result ConnectToNamedPort(Thread&, Handle&, u64 address) override;
    Result SendSyncRequest(Thread&, Handle) override;
    Result SendSyncRequestWithUserBuffer(Thread&, u64 address, u64 size, Handle) override;
    Result SetHeapSize(Thread&, u64&, u64 size) override;
    Result SetMemoryPermission(Thread&, u64 address, u64 size, MemoryPermission) override;
    Result SetMemoryAttribute(Thread&, u64 address, u64 size, u32 mask, u32 value) override;
    Result MapMemory(Thread&, u64 destination, u64 source, u64 size) override;
    Result UnmapMemory(Thread&, u64 destination, u64 source, u64 size) override;
    Result MapPhysicalMemory(Thread&, u64 address, u64 size) override;
    Result UnmapPhysicalMemory(Thread&, u64 address, u64 size) override;
    Result MapSharedMemory(Thread&, Handle, u64 address, u64 size, MemoryPermission) override;
    Result UnmapSharedMemory(Thread&, Handle, u64 address, u64 size) override;
    Result CreateTransferMemory(Thread&, Handle&, u64 address, u64 size, MemoryPermission) override;
    Result QueryMemory(Thread&, u64 destination, u32& page, u64 address) override;
    Result GetInfo(Thread&, u64&, InfoType type, Handle, u64 subtype) override;
    Result GetResourceLimitLimitValue(Thread&, i64&, Handle, LimitableResource) override;
    Result GetResourceLimitCurrentValue(Thread&, i64&, Handle, LimitableResource) override;
    Result GetResourceLimitPeakValue(Thread&, i64&, Handle, LimitableResource) override;
};

} // namespace lichii::os::svc
