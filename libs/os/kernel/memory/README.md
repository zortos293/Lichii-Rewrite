# Process memory

Link `os/kernel/memory` and include `os/kernel/memory/memory.hpp`. The namespace is
`lichii::os::memory`.

## Create a process

`Arena::Create(address_bits, options)` reserves exactly `2^address_bits` bytes between two
inaccessible 64 KiB guards. The accepted widths are 32 through 47. A host that cannot provide a
contiguous reservation returns null. The arena never silently changes the CPU address mask.
Pass `arena->Limits()` and the arena to `Process` (save the limits before moving the arena).
Keep the process alive through its last CPU thread. Stop threads, drain pins, and clear handles
before teardown. Code-memory handles hold their process.

`Regions()` describes the heap, physical alias, stack and kernel ranges. `Map` accepts a
page-aligned address, a whole number of 4 KiB guest pages and optional initial bytes. For text,
patch the image first and pass it with `MemoryType::Code` and `MemoryPermission::ReadExecute`.
The remainder of the mapping reads as zero. A guest execute bit never makes host data executable.
Use `Unmap` for these private allocations, not for heap, alias, physical or shared pages.

`Accounting()` reports bytes. For GetInfo 6/7 use `total` and `used`; for 21/22 subtract
`system_resource` from each. The process pays for private mappings, heap growth, new physical
pages and the private system resource, not for additional views. Pass a configured `ResourceLimit`
to share a physical budget. `FitBudget(available, footprint)` converts a host measurement into
the optional `fit_budget`. It limits extra Switch memory, never the console pool. The caller
supplies the measurement. No secure-resource slab consumption is estimated here.

## Hold checked guest pointers

```cpp
memory::Pins pins{thread.Owner().Memory()};
auto* input = pins.Access(address, size, MemoryPermission::Read);
auto* lock_word = pins.Word<u32>(mutex_address, MemoryPermission::ReadWrite);
auto stack = pins.Stack(sp, stack_bytes);
```

`Pins` borrows the address space. Keep its owner alive and keep the pins until all uses end,
including reply serialization, stack argument copies and atomic references. Check for null
before use. `Access` checks every byte and accepts an empty range as U0 specifies. `Word`
accepts `u16`, `u32` (default) and `u64` with both guest and host alignment equal to the word
size. Use `Read` for a load and `ReadWrite` for an update. `Stack` returns an optional read-only
byte span for the NVN frame. Refuse the call if empty (`!stack`); otherwise set
`frame.stack = *stack` and keep the pins through dispatch.

A pin preserves the mapping, not its contents. U2 owns atomic operations and ordering.
Overlapping unmap and reprotection return `Busy`; unrelated changes can proceed. A last
code-memory close waits for pins by deferring cleanup, without blocking the closing thread.
Use one `Pins` instance per request, not across concurrent calls. Fixed-storage test doubles
can use their own `AddressSpace::Access`; their storage must remain fixed for the whole request.
Unpinned U0 `Read` and `Write` require external exclusion of mapping changes.

## Integrate CPU and GPU tracking

For a raw CPU backend set `Options::direct_cpu = true` **before mapping any images**.
Build `cpu::Arena` from `arena->CpuBase()` and the same address width used at creation.
Refuse launch if that pointer is null or if any required mapping fails. Do not pass U0's
`Base()` directly, widen a failed range or retry with checked-only settings.

The native page size comes from the host. `minimum_host_page` can group native pages for
tests. Direct CPU mode accepts only whole host-page ranges, including both ends of a
view, and rejects partial mappings or permission changes with `InvalidMemoryRegion`.
This conservatively rejects even some edits that would leave equal permissions. A loader
can combine adjacent same-permission segments into whole native pages, but must reject
a layout that requires mixed permissions or holes within one page. Runtime callers must
propagate refusals. Quiesce guest execution during mapping transactions: the arena mutex
protects checked lookups, not instructions accessing the raw pointer during an edit.

Without direct CPU mode, checked code can use independent 4 KiB pages on larger hosts.
Neighbors then share the union of their host permissions. `CpuBase()` returns null on
these hosts even before any pages have been mapped. A fault handler cannot distinguish
a guest access that the host silently allowed.

Supply a non-owning `Options::observer` that outlives the arena. `Begin` gives the guest ranges
before a change, including both sides of an exclusive view. Drain GPU writes and release any
tracking protections there. Copy the ranges before returning. `End(true)` publishes the
change; `End(false)` means the old mappings remain. Reapply tracking for the resulting
host pages. `Invalidate` reports code ranges to evict from CPU dispatch. Callbacks run under
the arena mutex: do not reenter the address space or wait for work that needs it. Stop tracking
before destroying the arena. No host fault handler is installed here.

`MapMemory` and `MapProcessCode` lock the source and copy the exclusive view back on unmap,
including partial unmaps. `CodeMemory` and `CreateShared` instead use coherent shared sections:
writers and readers can use them simultaneously. Views start on a native page boundary.
Shared views can use free ASLR pages outside the heap and alias regions. The kernel range
places thread locals but does not reserve every page. Mapped thread locals still block a view.
Only checked, read-only shared views can end partway through a native page. The rest of
that page must be free and stays inaccessible until unmap. Writable, code and direct CPU
views require whole native pages. On Windows use 64 KiB-aligned destinations; the host can
refuse a view over a partial private reservation. There is no disconnected copy fallback
for a shared section.
Guest cache maintenance after writing generated code is a separate CPU/SVC operation.

## References and verification

Behavior and synthetic cases adapted from ScarletNX at
[e1ceb81](https://github.com/scarletnx/ScarletNX/tree/e1ceb819bd2b48d11322bafc7852584c6c0a5c84)
under GPL-3.0-or-later: `src/nx/memory/mem.c`, `src/nx/hle/svc/svc_mem.c`,
`tests/memory_accounting.c`, and `tests/memory_alias.c`. Their copyright notices are retained
in the corresponding source files. U4 owns SVC registers, handle validation and guest structures.
The tests exercise these operations directly, not through SVC dispatch.

Run `ctest --preset linux -R libs/os/kernel/memory` after building. The page oracle checks
every run after each randomized edit. Linux and Windows tests inspect the actual guard
permissions without provoking faults. Larger page sizes in that suite are simulated on a
4 KiB host.
