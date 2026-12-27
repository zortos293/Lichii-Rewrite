#include "os/svc/kernel.hpp"

#include <algorithm>
#include <random>

#include "base/log.hpp"

namespace lichii::os::svc {

using namespace result::svc;
using result::svc::kInvalidHandle;

namespace {

constexpr u64 kExceptionOffset = 0x148;
constexpr u64 kTrapDescriptor = 0x104;
constexpr u32 kUndefinedA64Syndrome = 1u << 25;

struct ExceptionFrame {
    std::array<u64, 9> x{};
    u64 lr, sp, pc;
    u32 pstate, afsr0{}, afsr1{}, esr;
    u64 far;
};
static_assert(sizeof(ExceptionFrame) == 0x78);

} // namespace

Kernel::Kernel(Ref<Process> owner, std::shared_ptr<service::ServiceRegistry> services,
               ipc::ServiceOptions options)
    : registry(std::move(services)), process(std::move(owner)),
      arena(dynamic_cast<memory::Arena*>(&process->Memory())),
      core_mask(process->Info().platform == Platform::Switch ? 7 : 0x3f),
      scheduler({.platform = process->Info().platform, .core_mask = core_mask}), sync(process), ipc(options) {
}

Guest::Guest(Ref<Process> process, std::shared_ptr<service::ServiceRegistry> registry,
             ipc::ServiceOptions options, Thunks thunks)
    : kernel_(std::make_unique<Kernel>(std::move(process), std::move(registry), options)) {
    kernel_->thunks = std::move(thunks);
}

Guest::~Guest() {
    Join();
}

Result Guest::Start(cpu::Registers initial, i32 priority, i32 core) {
    auto& kernel = *kernel_;
    if (kernel.started || !kernel.registry || !kernel.process->Info().id ||
        !kernel.process->Info().is_64bit || !kernel.arena || !kernel.arena->CpuBase()) {
        return kInvalidState;
    }
    kernel.started = true;
    kernel.default_core = core;
    kernel.entry_pc = initial.pc;
    auto& limits = kernel.process->Limits();
    if (!limits.Limit(LimitableResource::Threads) && !limits.SetLimit(LimitableResource::Threads, 96)) {
        return kLimitReached;
    }
    if (!limits.Limit(LimitableResource::Events) && !limits.SetLimit(LimitableResource::Events, 800)) {
        return kLimitReached;
    }
    if (!limits.Limit(LimitableResource::TransferMemories) &&
        !limits.SetLimit(LimitableResource::TransferMemories, 200)) {
        return kLimitReached;
    }
    std::random_device random;
    for (auto& word : kernel.entropy) {
        word = (u64{random()} << 32) | random();
    }
    const auto tls = kernel.arena->Regions().kernel.address;
    if (auto result =
            kernel.arena->Map(tls, Kernel::kLocalSize, MemoryType::ThreadLocal, MemoryPermission::ReadWrite);
        !result.Ok()) {
        return result;
    }
    Handle handle;
    if (auto result = kernel.Create(handle, initial, priority, core, true); !result.Ok()) {
        return result;
    }
    return kernel.Start(handle);
}

Result Kernel::Create(Handle& handle, cpu::Registers initial, i32 priority, i32 core, bool main) {
    if (core < 0 || core >= 6 || !(core_mask & (u64{1} << core))) {
        return kInvalidCoreId;
    }
    auto entry = std::make_shared<cpu::Registers>(initial);
    u64 id;
    {
        std::unique_lock lock{mutex};
        const auto free_slot = [&] {
            return std::ranges::find_if(slots_, [](const auto& slot) { return slot.expired(); });
        };
        auto slot = free_slot();
        if (slot == slots_.end()) {
            lock.unlock();
            scheduler.Reap();
            lock.lock();
            slot = free_slot();
            if (slot == slots_.end()) {
                return kOutOfResource;
            }
        }
        const auto index = static_cast<u64>(slot - slots_.begin());
        entry->tpidrro = arena->Regions().kernel.address + memory::kPage + index * kTlsSize;
        *slot = entry;
        id = next_id_++;
    }
    auto created = scheduler.Create(process, {id, entry->tpidrro, priority, core, u64{1} << core});
    if (!created) {
        return created.error();
    }
    auto& thread = **created;
    memory::Pins pins{*arena};
    auto* bytes = pins.Access(entry->tpidrro, kTlsSize, MemoryPermission::Write);
    if (!bytes) {
        return kInvalidCurrentMemory;
    }
    std::memset(bytes, 0, kTlsSize);
    const std::scoped_lock lock{mutex};
    if (stopped) {
        return kInvalidState;
    }
    thread.BindCpu(std::make_shared<Host>(*this, thread, entry));
    auto added = process->Handles().Add(*created);
    if (!added) {
        return added.error();
    }
    if (auto result = thread.WriteTlsHandle(*added); !result.Ok()) {
        process->Handles().Close(*added);
        return result;
    }
    if (main) {
        entry->x[1] = added->value;
    }
    handle = *added;
    return kSuccess;
}

Result Kernel::Start(Handle handle) {
    const std::scoped_lock lock{mutex};
    auto object = process->Handles().Find<Thread>(handle);
    auto* thread = dynamic_cast<GuestThread*>(object.Get());
    if (!thread || &thread->Cores() != &scheduler) {
        return kInvalidHandle;
    }
    const auto offset = thread->Info().tls_address - arena->Regions().kernel.address - memory::kPage;
    auto entry = slots_.at(offset / kTlsSize).lock();
    if (!entry || stopped) {
        return kInvalidState;
    }
    auto result = scheduler.Start(*thread, [this, entry](GuestThread& guest) {
        guest.Cpu().Run(*entry);
        std::unique_lock finish{mutex};
        --running_;
        if (handling && handling->thread_id == guest.Info().id && !stopped) {
            finish.unlock();
            Stop();
        } else if (running_ == 0) {
            stopped = true;
            done.notify_all();
        }
    });
    if (result.Ok()) {
        ++running_;
    }
    return result;
}

void Kernel::Stop(std::optional<cpu::Exception> exception, std::string error) {
    const std::scoped_lock lock{mutex};
    if (!stopped && !error.empty()) {
        host_error = std::move(error);
    }
    if (!exception && handling) {
        exception = handling->original;
    }
    if (exception && !fault) {
        fault = exception;
    }
    stopped = true;
    scheduler.Stop();
    done.notify_all();
}

bool Guest::Wait(Deadline deadline) {
    std::unique_lock lock{kernel_->mutex};
    if (deadline == kNoDeadline) {
        kernel_->done.wait(lock, [&] { return kernel_->stopped; });
        return true;
    }
    return kernel_->done.wait_until(lock, deadline, [&] { return kernel_->stopped; });
}

void Guest::Stop() {
    kernel_->Stop();
}

void Guest::Join() {
    Stop();
    kernel_->scheduler.Join();
    kernel_->process->Handles().Clear();
}

std::optional<cpu::Exception> Guest::Fault() const {
    const std::scoped_lock lock{kernel_->mutex};
    return kernel_->fault;
}

std::string Guest::HostError() const {
    const std::scoped_lock lock{kernel_->mutex};
    return kernel_->host_error;
}

void ThunkWait::Complete(u64 value) {
    const std::scoped_lock lock{mutex_};
    if (result_) {
        return;
    }
    result_ = Clock::now() < deadline_ ? value : timeout_value_;
    if (waiting_) {
        waiting_->Cores().Wake(*waiting_, kSuccess);
    }
}

std::optional<u64> ThunkWait::Await(Thread& self) {
    std::unique_lock lock{mutex_};
    if (!result_) {
        waiting_ = &self;
        const auto status = self.Cores().Block(self, lock, deadline_);
        waiting_ = nullptr;
        if (status == kTimedOut) {
            result_ = timeout_value_;
        }
    }
    return result_;
}

cpu::Next Host::Svc(cpu::Registers& registers, u32 number) noexcept {
    try {
        if (kernel_.thunks.Matches(registers.pc, number)) {
            std::shared_ptr<ThunkWait> pending;
            const auto result = Edit([&](memory::Arena&) {
                const std::unique_lock lock{kernel_.active_ipc};
                if (auto call = kernel_.thunks.invoke(registers); !call) {
                    kernel_.Stop({}, std::move(call.error()));
                } else {
                    pending = std::move(*call);
                }
                return kSuccess;
            });
            if (!result.Ok()) {
                kernel_.Stop({}, "Cannot pause guest for host call");
                return cpu::Next::Exit;
            }
            if (pending) {
                const auto value = pending->Await(self_);
                if (!value) {
                    return cpu::Next::Exit;
                }
                registers.x[0] = *value;
            }
        } else {
            Dispatch(*this, self_, number, std::span{registers.x}.first<8>());
            if (exception_result_) {
                FinishException(registers, *exception_result_);
                exception_result_.reset();
            }
        }
    } catch (const std::exception& error) {
        Log(LogLevel::Error, "svc", "SVC {:#x}: {}", number, error.what());
        kernel_.Stop({}, error.what());
        return cpu::Next::Exit;
    }
    return !exiting_ && kernel_.scheduler.Poll(self_, SafePoint::SvcExit) ? cpu::Next::Resume
                                                                          : cpu::Next::Exit;
}

cpu::Next Host::Poll(cpu::Registers&) noexcept {
    return kernel_.scheduler.Poll(self_) ? cpu::Next::Resume : cpu::Next::Exit;
}

cpu::Next Host::Raise(cpu::Registers& registers, const cpu::Exception& exception) noexcept {
    if (exception.kind != cpu::Exception::Kind::UndefinedInstruction ||
        self_.Owner().Info().platform != Platform::Switch) {
        kernel_.Stop(exception);
        return cpu::Next::Exit;
    }
    {
        std::unique_lock lock{kernel_.mutex};
        if (kernel_.handling && kernel_.handling->thread_id == self_.Info().id) {
            lock.unlock();
            kernel_.Stop(exception);
            return cpu::Next::Exit;
        }
        if (kernel_.handling) {
            kernel_.scheduler.Release(self_);
            kernel_.done.wait(lock, [&] { return kernel_.stopped || !kernel_.handling; });
        }
        if (kernel_.stopped) {
            return cpu::Next::Exit;
        }
        kernel_.handling = Kernel::UserException{self_.Info().id, exception};
    }
    if (!kernel_.scheduler.Poll(self_)) {
        return cpu::Next::Exit;
    }
    const auto address = kernel_.arena->Regions().kernel.address + kExceptionOffset;
    const auto flags =
        registers.negative << 31 | registers.zero << 30 | registers.carry << 29 | registers.overflow << 28;
    ExceptionFrame frame{.lr = registers.x[30],
                         .sp = registers.sp,
                         .pc = registers.pc,
                         .pstate = flags,
                         .esr = kUndefinedA64Syndrome,
                         .far = registers.pc};
    std::ranges::copy_n(registers.x.begin(), frame.x.size(), frame.x.begin());
    if (!kernel_.arena->Write(address, frame)) {
        kernel_.Stop(exception);
        return cpu::Next::Exit;
    }
    registers.x[0] = kTrapDescriptor;
    registers.x[1] = address;
    registers.sp = address & ~u64{15};
    registers.pc = kernel_.entry_pc;
    registers.negative = registers.zero = registers.carry = registers.overflow = 0;
    return cpu::Next::Resume;
}

void Host::ReturnFromException(Thread&, Result result) {
    exception_result_ = result;
}

void Host::FinishException(cpu::Registers& registers, Result result) {
    std::unique_lock lock{kernel_.mutex};
    if (!kernel_.handling || kernel_.handling->thread_id != self_.Info().id) {
        lock.unlock();
        kernel_.Stop({}, "ReturnFromException outside the handling thread");
        return;
    }
    const auto address = kernel_.arena->Regions().kernel.address + kExceptionOffset;
    const auto frame = kernel_.arena->Read<ExceptionFrame>(address);
    if (!result.Ok() || !frame) {
        const auto original = kernel_.handling->original;
        lock.unlock();
        Log(LogLevel::Warning, "svc", "ReturnFromException {:#x} at {:#x}, instruction {:#x}", result.raw,
            original.address, original.detail);
        kernel_.Stop(original);
        return;
    }
    std::ranges::copy(frame->x, registers.x.begin());
    registers.x[30] = frame->lr;
    registers.sp = frame->sp;
    registers.pc = frame->pc;
    registers.negative = frame->pstate >> 31;
    registers.zero = frame->pstate >> 30 & 1;
    registers.carry = frame->pstate >> 29 & 1;
    registers.overflow = frame->pstate >> 28 & 1;
    kernel_.handling.reset();
    kernel_.done.notify_all();
}

u64 Host::Ticks() noexcept {
    using namespace std::chrono;
    const auto model =
        self_.Owner().Info().platform == Platform::Switch ? cpu::Model::CortexA57 : cpu::Model::CortexA78C;
    const auto hz = cpu::TickFrequency(model);
    const auto ns = static_cast<u64>(duration_cast<nanoseconds>(Clock::now().time_since_epoch()).count());
    return ns / 1'000'000'000 * hz + ns % 1'000'000'000 * hz / 1'000'000'000;
}

} // namespace lichii::os::svc
