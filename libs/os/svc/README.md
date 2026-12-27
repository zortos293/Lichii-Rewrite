# Running one guest process

Link `os` for service registration or `os/svc` for the dispatcher alone. Include
`os/svc/guest.hpp`. The caller owns loading, configuration and service selection.

1. Map the images and stack into a `memory::Arena` with `direct_cpu = true`. Create
   the A64 CPU with the arena's `CpuBase()` and matching address width. Attach it once
   to the kernel `Process`, which owns the arena and its resource limits. Supply a
   nonzero process ID (for example, `loaded.CreateProcess(0x51)`) for IPC and the HID
   applet resource user ID. A homebrew program ID can still be zero. A checked-only
   large-page arena cannot run guest code.
2. Create one `std::shared_ptr<service::ServiceRegistry>` per process. Call
   `service::InstallFamilies(*registry)`, then register any overrides, before starting.
3. Pass the loader's PC, SP, priority and core. Use normal process entry, not the
   homebrew loader ABI. `Start` supplies X1 and TPIDRRO. X0 and LR remain as loaded.

```cpp
svc::Guest guest{process, registry};
if (auto result = guest.Start(registers, priority, core); !result.Ok()) {
    return result;
}
const bool finished = guest.Wait(deadline);
guest.Join();
const auto fault = guest.Fault();
```

`Wait` uses an absolute steady-clock deadline. It returns false on timeout. A true
result can mean process exit, the last thread exiting, a fault, or an explicit stop.
Check `Fault()` after joining. `Stop()` requests cooperative exit and interrupts
kernel waits. Unblock any external service calls before joining. `Join()` also requests
stop, joins all workers, then clears the handle table while the registry is still alive.
Destruction does the same. Use one owner for `Start` and `Join`; do not restart a guest.

## Dispatch and memory

The generated table unpacks X0–X7. The CPU has already advanced PC. A thread's Host
returns to guest execution only after a scheduler poll. This reacquires the core that
IPC or a blocking wait released. `GetSystemTick`, CNTPCT and CNTVCT use the same
steady-clock epoch as the default `time:u` source, at the selected CPU model's rate.

The first 64 KiB of the kernel region holds the process-local page and 512-byte TLS
slots. Each slot stays reserved until its CPU binding dies. The default live-thread
limit is 96 if the loader supplies none. A handle to an exited thread can retain its
slot. The scheduler collects exited workers before a full slot table rejects a new
thread. The process has 120 slots and uses ordered cores, three on Switch or six on Switch 2.

## Switch 1 undefined instructions

For an A64 `UndefinedInstruction`, the guest gets the first chance to handle the trap.
The kernel enters the process at its initial PC with X0 = `0x104` and X1 pointing to the
`0x78`-byte frame at `GetInfo(UserExceptionContextAddress) + 0x148`. SP points just
below the frame, aligned to 16 bytes. The frame belongs to one thread at a time.
The CPU reports an undefined instruction, not a distinct system-register syndrome.
The frame records that class with the A64 instruction length and the faulting PC.

Only the handling thread can restore X0–X8, LR, SP, PC and NZCV with
`ReturnFromException(0)`. The kernel does not advance the saved PC. A nonzero result
or an exit during delivery leaves the fault visible to `Guest::Fault()`. A nested
fault stops the process. Breakpoints and memory faults still stop directly.

The ABI follows [Switchbrew's exception handling notes](https://switchbrew.org/wiki/SVC#Exception_handling)
and the libnx authors' [trap descriptor and frame](https://github.com/switchbrew/libnx/blob/846b36ed45ee65afaafc683edc77cb115b58c689/nx/include/switch/arm/thread_context.h#L37-L97).
The [libnx entry stub](https://github.com/switchbrew/libnx/blob/846b36ed45ee65afaafc683edc77cb115b58c689/nx/source/runtime/exception.s#L19-L27)
declines an exception when the application supplies no handler. That is not a guest pass.

## Resource lifetimes

`CreateEvent` reserves one event until the last reference to either endpoint goes away,
including references held by waiters. It uses the process limit, defaulting to 800.

`CreateTransferMemory` (0x15) lends a nonempty, page-aligned range of read-write
Normal, CodeData or AliasCodeData pages of one type, with no existing attributes.
The owner keeps the same address and memory type. `QueryMemory` shows `Locked` and
the requested owner permission: none, read or read-write. One transfer counts against
the process limit (default 200), without charging for the pages again.

Keep the `Ref<TransferMemory>` received over IPC for the lifetime of the loan.
Closing the sender's handle does not unlock a service's copy. The last release
restores read-write access in place, including on failed handle insertion and
process teardown. This only widens access: it does not move the pages or revoke
checked pins. An owner pointer is not a separate service mapping.

Before a mapping change, the caller releases its core, serializes with other editors,
then pauses the scheduler. If other guest execution cannot quiesce within one second,
the SVC returns `Busy`. Concurrent IPC still holds checked pins. The arena refuses
incompatible host-page boundaries rather than widening permissions.

Unimplemented handlers keep their generated named refusals. This includes dynamic
executable operations and `MapTransferMemory`/`UnmapTransferMemory` (0x51/0x52).
The dispatcher does not enable A32,
install a debugger, emulate cache operations or implement a permission-lock attribute.
IPC defaults to `MissingCommands::Refuse`; pass a different `ipc::ServiceOptions` only
when the caller explicitly selects another policy. Declared IPC stubs retain U1's behavior.

## Verification and sources

Run `ctest --preset linux -R '/svc/'` after building. `libs/os/svc/calls` drives both
register layouts and reproduces the prerequisite and 21 comparisons from
[Amberlith's SVC suite](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_svc.c)
with scripted calls on a scheduler worker. It does not run the NRO. `tests/svc/guest`
runs synthetic A64 programs on the recompiler, including a transfer handle copied
to `nvdrv` over CMIF. `tests/svc/relro` and `tests/svc/transfer` run the protected
write and read tests in separate processes because Catch2 resets signal handlers
between test cases.

Transfer permissions and lifetime follow [ScarletNX](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/hle/svc/svc_mem.c#L1069-L1107)
and [Lichii](https://github.com/zortos293/lichii/blob/ce9a6ca748bb841702f7b91dbaad85fc187c6cb6/src/core/hle/kernel/svc/svc_transfer_memory.cpp#L30-L73).
The fault test uses the default work size computed by [libnx 4.12 BSD](https://github.com/switchbrew/libnx/blob/7644c9b26099aa2d2145bc72a21ee24190e92085/nx/source/services/bsd.c#L51-L80).

Thread, event, port and information-query behavior follows ScarletNX
[svc.c](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/hle/svc/svc.c)
and [svc_mem.c](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/hle/svc/svc_mem.c).
The adapted files retain the ScarletNX, Eden, yuzu and Amberlith notices.
