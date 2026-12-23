# OS contracts

Include `os/kernel/types.hpp` for the shared kernel types. Each `Process` owns its address space
and handle table. Construct kernel objects with `MakeRef<T>()`. Look up a handle on its calling
`Thread` so the two pseudo-handles resolve correctly. A lookup holds a reference even if another
thread closes the handle. At process teardown, stop the threads and clear the handle table before
dropping the process: threads and transfer memories hold their owner.

| Unit | Entry point | Responsibility |
|---|---|---|
| U1 | `os/ipc/wire.hpp`, `os/ipc/service.hpp` | Map checked descriptors, resolve handles, route sessions, domains and control requests. Serialize the reply only after allocating all output handles. |
| U2 | `Thread`, `CoreSet`, `Waitable` | Run one host thread per guest thread. Own priority changes, blocking, waking and core selection. |
| U3 | `AddressSpace`, `SharedMemory` | Own the guest arena, mappings and permissions. Notify GPU memory tracking about mapping changes. Register fault handling through `cpu/fault`. |
| U4 | `os/svc/svc.hpp`, generated `os/svc/hos.svc.hpp` | Override `SvcHandlers` methods. Pass the first eight integer registers to `svc::Dispatch`; the PC already points past the SVC. |
| U7 | `ProcessInfo`, `Process::AttachCpu`, `Thread::AttachCpu` | Set the guest ABI and platform. Attach CPU objects before starting the guest. |

`AddressSpace::Access` checks bounds and permissions, not lifetime. A caller that can race an
unmap must keep the mapping stable while accessing it. The kernel's `MemoryInfo` describes a
region, not the byte layout of the guest structure written by `QueryMemory`.

The `cpu::Process` and `cpu::Thread` types are forward declarations. The OS can compile, dispatch
SVCs and test IPC without linking a CPU backend.
