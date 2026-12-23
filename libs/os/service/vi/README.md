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
The relay accepts the libnx `IGraphicBufferProducer` connect and disconnect parcels
over mapped and auto-selected buffers. It does not queue CPU frames or execute GPU
commands. No compositor, hotplug source, mode changes, service permission model,
NVN window ABI, texture acquisition, present queue or renderer is provided here.
Command 2103 has no verified semantics and remains undeclared. `@stub` declarations
are counted placeholders, not supported behavior.

`ctest --preset linux -R libs/os/service/vi` uses synthetic HIPC messages in a kernel
arena, `memory::Pins`, strict dispatch and a simulated core set. It ports the
three Amberlith service-family VI checks and exercises window startup, event signals,
bad buffers, stale IDs and teardown. It does not boot an NRO or draw a frame.

## Sources

- [ScarletNX vi.c](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/hle/services/vi.c):
  display geometry, parcels, scaling and indirect memory. We reject invalid dimensions
  and short native window buffers rather than wrapping sizes or opening unusable layers.
- [Amberlith RunVi](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_service.c#L3084)
  and [judges](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/serviceref.c#L1940).
- [libnx display startup](https://github.com/switchbrew/libnx/blob/846b36ed45ee65afaafc683edc77cb115b58c689/nx/source/display/default_window.c)
  and [VI commands](https://github.com/switchbrew/libnx/blob/846b36ed45ee65afaafc683edc77cb115b58c689/nx/source/services/vi.c).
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
