# Scheduling and waits

Create one `Scheduler` for the guest cores and one `Synchronization` per process. Use the
process's own `ResourceLimit` for live threads, including threads that have not started. The
loader supplies the limits and the allowed core mask. The scheduler defaults to ordered cores;
set `core_mask = 0x3f` for six. `CoreMode::Host` leaves execution order to the host.
`Automatic` follows ScarletNX's policy (ordered on Switch, host on Switch 2).

## Thread lifecycle

1. Call `Create` with a unique ID, mapped TLS, priority, initial core and affinity.
   Install the thread in its process's handle table and call `WriteTlsHandle` for the
   reported firmware. Handle creation, allocation of TLS and the initial registers belong
   to the caller.
2. Before `Start`, use `GuestThread::BindCpu` with a shared `cpu::Host`. Keep only a
   non-owning reference to the guest in that host. The CPU thread keeps its host alive;
   the guest keeps its process and arena alive.
3. `Start` reserves a place on a core or in its queue before returning. Its callback runs
   on a dedicated host thread, with `cpu::kHostStackSize` by default. Run guest code from
   that callback only. Returning signals exit and releases the live-thread reservation.
4. From `Host::Poll` call `scheduler.Poll(self)`. At SVC exit call
   `scheduler.Poll(self, SafePoint::SvcExit)` **before** returning to the guest. Both
   reacquire a released core. Return `cpu::Next::Exit` on false. Do not advance the PC:
   the CPU has already advanced it. Only a branch poll defers priority preemption for
   a nonzero TLS disable count. `ClearInterrupt` clears the corresponding flag.
5. Release before a blocking host operation. `Block` returns holding the caller's mutex,
   without a core. Call `Acquire` with no locks held before resuming guest execution.
   [IPC](../../ipc/README.md) already releases the core. Pass `AnotherThreadRunning(client)`
   as its reply-hold predicate. `LendForFault` is for a safe, blocking callback on the
   affected guest's own worker, **not** an asynchronous signal handler. It keeps a
   preemption-disabled worker on its core instead of executing coreless guest code.
6. `Pause` waits for safe points and rolls back on timeout. `Stop` requests cooperative
   exit and interrupts waits. Unblock any external host calls, then `Join` from the owner,
   clear process handles and drop the remaining references. Joining closes admission.
   Keep the scheduler and synchronization objects alive through the join.

The scheduler applies priority then FIFO order. It asks holders to poll rather than
reassigning a core underneath a running guest. A waiter spins for at most `spin` before
parking, and only if the ready and running threads fit in `host_capacity`. Zero disables
spinning. To request host pinning, supply the available CPU IDs and a thread-safe `bind`
function. It runs on the selected worker. The default makes no host affinity calls.

## Synchronization

Use `Deadline{}` for a zero timeout, `kNoDeadline` for infinity and an absolute steady-clock
deadline otherwise. `Wait` accepts a span or a guest handle array. It holds the objects
through deregistration even if the guest closes their handles. `Cancel` applies to this
wait only; it does not cancel a mutex owner or an address waiter.

Use `Synchronization::SetPriority` for base-priority changes. The wait graph recomputes
donations through chains and cycles. `Lock` checks the owner word with bit 30 set.
`Unlock` transfers the waiter tag before waking the next owner. `WaitCondition` drops
the lock and `SignalCondition` either reacquires it or joins the mutex queue. A condition
wait can still time out after that move. Wait queues store guest addresses, not host
pointers. Only individual memory operations hold `memory::Pins`.

## Verification

Run `ctest --preset linux -R tests/kernel`. For timing, run
`build/linux/tests/kernel/test-tests-kernel-cores '[.benchmark]'` separately.
The two-thread case counts token transfers. The six-core case reports elapsed time per
yield across twelve workers. Host mode makes no guarantee that a yield switches threads.

The table maps the checks in ScarletNX's GPL-3.0-or-later
[tests](https://github.com/scarletnx/ScarletNX/tree/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/tests)
to the C++ fixtures. Counts are the **reference** executions, including loops and helper
checks, not counts of Catch2 assertions. The scheduler and synchronization behavior comes
from [thread.c and sync.c](https://github.com/scarletnx/ScarletNX/tree/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/hle/kernel).

| Reference file and lines | Checks | Fixture and differences |
|---|---:|---|
| kernel_cores 384–503 | 23 | `cores`: wait, release, priority, idle migration, mask, IPC predicate. The blocking call stands in for renderer work; no renderer hook or trace counters. |
| 504–677 | 28 | Yields and CPU shares. The binding callback records CPU IDs without changing host affinity. |
| 678–829 | 29 | Start ordering, launch failure, ownership, TLS, resource limits, retained handles. No C pool slots, stale OS thread-number lookup or reference log strings. |
| 830–994 | 25 | Cooperative pause, timeout, resume, host mode and mode selection. |
| 995–1069 | 13 | Wake batch and fault lending. Condition variables replace the pending wake-word buffer. No real GPU fault. |
| 1070–1168 | 15 | TLS, deferred preemption, SVC exit and core 5. No coreless execution or log counters. |
| kernel_mutex 140–276 | 39 | `mutex`: ownership, fallback tag, transitive priority, changed base, marked conditions, late and signaled waiters. |
| 277–333 | 9 | `wait`: join target. `mutex`: changed or invalid owner, condition reacquisition. |
| 334–402 | 39 | `mutex`: address signal matrix, priority, word and doubleword waits. |
| 403–455 | 14 | `mutex`: inaccessible pages and mapping changes during waits. |
| kernel_wait 120–166 | 12 | `wait`: handle-free sleep, array bounds, invalid and stale handles. |
| 167–209 | 12 | `wait`: signal order, cancellation, timeout, join and pseudo-handles. |
| 211–232 | 4 | `wait`: close with a retained reference and exhaust/release the U0 event budget. No fixed event pool or event-allocation SVC. |

`amberlith` reproduces the [sched prerequisite and seven order checks](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/docs/families/Kernel.md)
with host callbacks and controlled wakeups. It does not execute the NRO, its watchdog
or libnx. `binding` separately runs four synthetic A64 instructions through the recompiler
in a guarded arena. Its scripted host checks the advanced PC and a real request to poll.
Neither test implements an SVC handler.

`tests/svc/guest` also runs the placement check with synthetic A64 code and the real
SVC handlers. It maps a stack from writable image data before `CreateThread`, then
checks the child's core and priority in the original pages after `UnmapMemory`.
