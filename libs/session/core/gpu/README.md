# Guest NVN calls and presentation

The session looks for one defined, public A64 `nvnBootstrapLoader` function. The
[loader](../../../os/loader/README.md#optional-export-redirect) reads an NRO's MOD0
dynamic table or the header-declared ELF64 tables across a plain ExeFS application's
NSOs. It copies a single branch into staged text and maps the adapter's `svc; ret`
pairs in a separate RX image before creating the CPU. A missing, malformed or
ambiguous export installs no route. The guest handles its own imports and relocations.
No instruction pattern or title-specific lookup is used.

The SVC guest checks the immediate, advanced PC and pair alignment. Other SVCs still
use the generated table. A matching thread releases its core and pauses the scheduler
under the same lock as mapping edits. It also waits for IPC handlers that released
their cores but still have access to guest pages. The GPU owner checks `Guest::Trap`
and passes X0–7 and the low S0–7 lanes to the generated A64 adapter. The current
routes need no stack arguments. Only a successful call updates X0.

Register the G6 tracker **before** entering the CPU, even with lazy Vulkan creation.
C2 holds the registration for the duration of a guest run, including during SVCs.
The first matching call or queued CPU framebuffer opens Vulkan on one owner thread.
By default `session::Guest` uses a surface-free
device and no window resolver. Headless sessions cannot initialize an NVN window
and never call `Present` or signal `Presented`.

## Windowed launch

Supply the initial `LxSurface` to `session::Guest` before `Start`. Keep the external
parent alive through `Join`. For a redirected NVN image, the graphics owner creates and
polls a [host window](../../../host/window/README.md) from launch, before Vulkan is needed.
It resizes the renderer from the drawable
size at presentation and releases Vulkan before losing the native surface. A close
request or surface loss stops the guest through `WaitUntil`. Surface replacement
during a run is not supported.

The session retains the VI endpoint registered for this process. A separate 60 Hz
clock signals `Vsync` at VI's emulated refresh rate, including before the first NVN
call. The native pointer must identify an aligned A64 libnx
[NWindow](https://github.com/switchbrew/libnx/blob/846b36ed45ee65afaafc683edc77cb115b58c689/nx/include/switch/display/native_window.h#L17-L21)
with [NWin magic](https://github.com/switchbrew/libnx/blob/846b36ed45ee65afaafc683edc77cb115b58c689/nx/source/display/native_window.c#L61-L92)
and a created, initialized
[Binder](https://github.com/switchbrew/libnx/blob/846b36ed45ee65afaafc683edc77cb115b58c689/nx/include/switch/display/binder.h#L8-L14).
The signed binder ID at byte 12 must resolve via `FindWindow`. The VI parcel's ID
at byte 24 is not the native object. See the [libnx notice](../../../os/service/vi/README.md#sources).
No commercial native-window layout is inferred.

On an ordered queue completion, the session checks the opening again and calls
`VulkanRenderer::Present`. Only a successful `PresentImage` with an accepted
`vkQueuePresentKHR` and a completed source blit fence signals `Presented`. That is
source completion, not proof of scanout. A stale opening, suspended surface,
retry or Vulkan failure stops this path without that signal.

The same owner polls the [VI CPU queue](../../../os/service/vi/README.md) when
windowed. This does not bypass the bootstrap requirement. The renderer stages
the full padded Maxwell block grid, crops to the visible dimensions and uses
the same swapchain blit and fences. There is no guest GPU submission for a CPU
frame. No IPC or display lock crosses the upload or presentation. Only an
accepted present and a still-live VI completion increment the frame count.
The session joins the owner before reading that count.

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
after fence and writeback, and checks each `Complete`. Pins cover these operations
and are gone before `Resume`. When an event blocks a queue, the owner keeps the
submission target and a weak reference to a one-shot result. The caller leaves the
scheduler pause and IPC lock before parking on that result. A producer can then run
on the same core. A completion before the caller parks is retained. A finite sync
wait can expire without retiring any work, and Stop cancels even an infinite wait.
No register or call-memory borrow survives the handoff. Renderer, resource or
adapter failures stop the guest. The worker joins before the process releases its arena.

## Verification

Build with the Linux preset and run `ctest --preset linux -R 'tests/session-gpu'`.
The synthetic A64 program in `tests/session-gpu/guest.s` starts at its NRO entry,
rejects an out-of-range SVC, looks up NVN calls, checks a queue fence, reads back a
uniform upload and tests pool protection before and after finalization. Another core
issues rejected IPC requests and resizes its heap. Additional modes test stopping a
live caller, a bad pointer and a failed renderer mapping. Event modes check a 50 ms
wait against the guest tick counter, a same-core CPU producer releasing a queued add,
and Stop during an unbounded wait.

`tests/session-gpu/exefs` launches an original unsigned synthetic application through
`lichii-run --until-exit --exefs`. Its `rtld` checks that the import slot is empty,
writes the address of `subsdk3`'s bootstrap and enters `main`. The program uses
`nvnDeviceGetProcAddress`, submits a uniform update on lavapipe and checks that byte
offset 20 changed from zero to `0x6543abcd` while both neighboring words stayed zero.
A wrong expected word, missing definition or second definition must hit a guest breakpoint.
This is a headless writeback test, not a presentation test.

`tests/session-gpu/window` compiles a separate synthetic C++26 A64 NRO. It opens VI
over HIPC, waits on refresh, constructs a libnx-layout prefix from the returned
parcel and resets the presenting event after each present. It rotates two filled
textures, closes and reopens VI, renders a red clear and verifies the result on
the Xvfb root window under lavapipe. Other modes check stale acquisition, parcel
rejection, headless refusal and destruction of the X11 parent while waiting on VI
both before the first NVN call and after the last one.

Set `LICHII_AMBERLITH_NRO` as in [the public runner](../../../../tests/amberlith/README.md)
to also check installation against the pinned NRO. The export test is not a suite run.
The [public layer](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/nvnlayer/source/layer.c#L270-L318)
uses the two-stage resolver. The session uses the [guest adapter](../../../gpu/nvn/guest/README.md)
and its API 55.8 configuration. It cannot draw deko3d commands or supply missing
texture or program state.
