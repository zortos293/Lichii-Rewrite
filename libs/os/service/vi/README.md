# Switch 1 display services

`InstallFamilies(registry)` registers `vi:m`, `vi:s` and `vi:u`. Use one registry per
application. To drive the display from session code, retain the endpoint by registering
VI again **before** opening any guest sessions:

```cpp
auto display = os::service::vi::Register(registry);
```

- AM assigns nonzero layer IDs below `0x10000`. VI allocates managed and stray IDs from
  `0x10000` upward. A display connection owns at most eight layers, shared with its
  relay and manager. Closing the last display or dropping those sessions releases
  the layers. The binder ID in the native window parcel at byte `0x18` identifies one
  opening, not the lifetime of the layer.
- Resolve a binder ID with `display->FindWindow(id)`. A missing result means there
  is no live window with that ID. The snapshot contains the layer ID and VI scaling
  mode, not a guest pointer or a host surface. The adapter that knows the guest
  window layout must resolve the binder; a native window pointer is **not** an ID.
- Call `display->Presented(id)` on actual presentation completion. It returns false
  for a stale binder. Submitting a queue does not prove presentation. Call
  `display->Vsync()` on each emulated refresh, independently of presentation.
  This unit has no clock thread. A copied event stays signaled until reset.

The default screen advertises 1920 × 1080 and uses a 1280 × 720 handheld mode.
The relay accepts libnx `IGraphicBufferProducer` parcels over mapped and auto-selected
buffers. A CPU connection can register up to 64 preallocated slots (14), dequeue a
matching slot (3), request its flattened graphic buffer (1) and cancel it (8).
Registration supports one uncompressed block-linear RGBA8 plane, generic 16Bx2,
with 64-byte pitch alignment. The supported storage grid is at most 4096 × 2304
pixels including padding. The plane must fit a live nvmap allocation in the
opening process. Slots on one producer cannot overlap. Only a free slot can be
replaced or removed. Disconnect (11) drops the whole set.

The availability event is a wakeup, not a lease. Dequeue checks the backing again.
New or canceled slots have no outstanding work and return a zero-count multi-fence.
Cancel with a nonempty fence fails. `QueueBuffer` (7) requires a requested slot,
the 84-byte libnx input, interval one and otherwise zero fields, including crop,
transform and fence. Without a consumer or on rejection the slot stays dequeued.

`Register(registry, true)` enables a CPU consumer. Each accepted queue copies the
plane while the nvmap ID is live and its pages are pinned. At most three snapshots
wait for the graphics owner. The slot remains busy while queued or acquired.
`Acquire()` hands the owner immutable bytes, not a guest mapping. Call
`Complete(frame, presented)` once after the read. Failure releases the slot but
does not signal presentation. Disconnect and layer close discard pending frames;
a late completion cannot release a replacement slot or signal the new opening.

`GetBufferHistory` (17) takes one signed 32-bit count on a connected CPU producer.
It returns the last eight accepted queues at most, newest first, limited to the
requested count. Each connection to a layer starts at frame 1. Disconnect or
layer close clears the history. A rejected queue or cancellation adds no entry.

The reply payload is a status, a count, the entries and a final zero status.
A nonpositive request returns `BadValue` (-22), zero count and zero status.
A malformed request or short output fails the transaction without writing a reply.
Each 32-byte entry contains a 64-bit frame number, two signed 64-bit times, a
32-bit state and four zero bytes. Times are monotonic nanoseconds at queue
acceptance and successful `Complete`, not an estimate of scanout. The second
time stays zero until success. State changes from queued (2) to acquired (3)
to free (0), including release after a failed present.

This is Amberlith's emulator layout B. The console layout is unknown.

No compositor, hotplug source, mode changes, service permission model,
NVN window ABI, texture acquisition or renderer is provided here.
Command 2103 has no verified semantics and remains undeclared. `@stub` declarations
are counted placeholders, not supported behavior.

`ctest --preset linux -R libs/os/service/vi` uses synthetic HIPC messages in a kernel
arena, `memory::Pins`, strict dispatch and a simulated core set. It ports the
three Amberlith service-family VI checks and exercises window startup, event signals,
bad buffers, stale IDs and teardown. It does not boot an NRO or draw a frame.

## Sources

- [ScarletNX vi.c](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/hle/services/vi.c):
  display geometry, parcels, scaling and indirect memory. Transaction 17 there
  returns status alone. We reject invalid dimensions
  and short native window buffers rather than wrapping sizes or opening unusable layers.
- [MaranBr's Eden history implementation in Lichii](https://github.com/zortos293/lichii/commit/13f11ebf49fdf2394784d046950a368805260382)
  (GPL-3.0-or-later): reply layout, state values, numbering, limit and order.
  We track actual consumer events instead of setting both times when queuing.
- [Amberlith Display](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/docs/families/Display.md)
  and [binder judge](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/binderref.c)
  (GPL-3.0-or-later): parcel framing and cases after zero, three and ten frames.
- [Amberlith RunVi](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_service.c#L3084)
  and [judges](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/serviceref.c#L1940).
- [libnx display startup](https://github.com/switchbrew/libnx/blob/846b36ed45ee65afaafc683edc77cb115b58c689/nx/source/display/default_window.c)
  and [VI commands](https://github.com/switchbrew/libnx/blob/846b36ed45ee65afaafc683edc77cb115b58c689/nx/source/services/vi.c).
- [libnx producer parcels](https://github.com/switchbrew/libnx/blob/dbcc1beafc6b47b5ffbeb8ba82463a7d45da40bb/nx/source/display/buffer_producer.c),
  [native window](https://github.com/switchbrew/libnx/blob/dbcc1beafc6b47b5ffbeb8ba82463a7d45da40bb/nx/source/display/native_window.c),
  [graphic buffer](https://github.com/switchbrew/libnx/blob/dbcc1beafc6b47b5ffbeb8ba82463a7d45da40bb/nx/include/switch/nvidia/graphic_buffer.h)
  and [framebuffer layout](https://github.com/switchbrew/libnx/blob/dbcc1beafc6b47b5ffbeb8ba82463a7d45da40bb/nx/source/display/framebuffer.c).
  The libnx notice also covers the ioctl reference in `../nv`:

> Copyright 2017-2018 libnx Authors
>
> Permission to use, copy, modify, and/or distribute this software for any purpose with or
> without fee is hereby granted, provided that the above copyright notice and this
> permission notice appear in all copies.
>
> THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES WITH REGARD
> TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS. IN
> NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL
> DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER
> IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN
> CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
