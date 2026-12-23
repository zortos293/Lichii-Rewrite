# Guest NVN calls in a headless session

The session looks for a defined, public A64 `nvnBootstrapLoader` function. The loader
reads the NRO's MOD0 dynamic table, including the ELF64 symbol count from `DT_HASH`.
It copies a single branch into the staged text and maps the adapter's `svc; ret`
pairs in a separate RX image before creating the CPU. The source NRO, build ID and
link register stay intact. A missing, malformed or ambiguous export installs no route.
This path does not search for instruction patterns, patch by title or redirect NSOs.

The SVC guest checks the immediate, advanced PC and pair alignment. Other SVCs still
use the generated table. A matching thread releases its core and pauses the scheduler
under the same lock as mapping edits. It also waits for IPC handlers that released
their cores but still have access to guest pages. The GPU owner checks `Guest::Trap`
and passes X0–7 and the low S0–7 lanes to the generated A64 adapter. The current
routes need no stack arguments. Only a successful call updates X0.

Register the G6 tracker **before** entering the CPU, even with lazy Vulkan creation.
C2 holds the registration for the duration of a guest run, including during SVCs.
The first matching call opens a surface-free device on one owner thread. A program
that never calls NVN needs no Vulkan driver. The session keeps VI's display endpoint
for this opening. There is no window acquisition, refresh clock or presentation here.
Headless Vulkan rejects presentation, and this path never signals `Presented`.

## Memory and completion

Pool mappings require a complete host-page-aligned private heap or code-data range.
A shared lease holds the U3 pin through replay and unmaps G6 before releasing the pin.
The pin excludes unmap, aliasing and permission changes. Rather than write-protecting
memory while host SVCs can access it, this synchronous path invalidates all pool
generations before returning memory to the guest. This costs extra transfers.

Upload leases use temporary private pages from the top of the kernel region while
CPU and IPC users are paused. The owner checks `WillWrite` before staging, excludes
these pages from guest argument access and requires all uploads to retire and unmap
before returning. A GPU address is not a host pointer or a staging address.

Only the owner pumps the adapter. It consumes Vulkan completions outside `Pump`,
after fence and writeback, and checks each `Complete`. Call pins are gone before
`Resume`. Current waits only target earlier submissions. An unresolved dependency
fails the call rather than polling with the producer paused. Supporting a future
guest producer requires parking the waiter outside the pause. Renderer, resource
or adapter failures stop the guest. The worker joins before the process releases
its arena.

## Verification

Build with the Linux preset and run `ctest --preset linux -R 'tests/session-gpu'`.
The synthetic A64 program in `tests/session-gpu/guest.s` starts at its NRO entry,
rejects an out-of-range SVC, looks up NVN calls, checks a queue fence, reads back a
uniform upload and tests pool protection before and after finalization. Another core
issues rejected IPC requests and resizes its heap. Additional modes test stopping a
live caller, a bad pointer and a failed renderer mapping.

Set `LICHII_AMBERLITH_NRO` as in [the public runner](../../../../tests/amberlith/README.md)
to also check installation against the pinned NRO. The export test is not a suite run.
The [public layer](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/nvnlayer/source/layer.c#L270-L318)
uses the two-stage resolver. The session uses the [guest adapter](../../../gpu/nvn/guest/README.md)
and its API 55.8 configuration. It cannot draw deko3d commands or supply missing
texture, program or window state.
