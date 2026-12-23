# Game windows

`lichii::host::Window` starts headless. The session owns it on one thread, calls `SetSurface` on that
thread, and calls `Poll` there even when the game is paused. `State()` reports the drawable size in
pixels. An empty display field means the system did not report a value.

| `LxSurface.kind` | Result of `Native()` |
|---|---|
| `LX_SURFACE_NONE` | `std::monostate`, no connection or window |
| `LX_SURFACE_X11` | `XcbSurface`, a child of the supplied XID on the default display |
| `LX_SURFACE_OWN_WINDOW` | `WaylandSurface` on Linux with `XcbSurface` fallback, `Win32Surface` on Windows |
| `LX_SURFACE_WIN32` | `Win32Surface`, an independent top-level window positioned at the supplied HWND |
| `LX_SURFACE_ANDROID` | `AndroidSurface`, a retained `ANativeWindow*` in this process |

The Windows frontend is neither parent nor owner. Both relationships can
[attach the input queues](https://devblogs.microsoft.com/oldnewthing/20130412-00/?p=4683).
On X11 an owned window handles `WM_DELETE_WINDOW` as `CloseRequested`. For an embedded child,
the frontend handles close and the game sees surface loss when the parent disappears.
On Android the activity sends new sizes and scales, and detaches the surface before it goes away.
An Android pointer is valid only for a local call. It cannot travel over the session socket.

## Renderer lifetime

`host/window/native/surface.hpp` contains the borrowed handles for the renderer. The listener runs
synchronously and can read `Native()` and `State()`. It must not call back into a mutating window method.

- `SurfaceReplaced` supplies the new handles and the initial state. A size change on the same handle
  does not replace it. A failed open leaves the previous surface attached.
- `SurfaceLost` runs before the window releases its resources. The system may already have destroyed
  the underlying drawable. Stop presenting and release the renderer's surface before the listener returns.
- `CloseRequested` leaves the window attached. The session decides when to stop.

If presentation detects loss first, call `LoseSurface()` on the window thread. To shut down, detach
with `SetSurface({})` before destroying the window. The destructor frees resources without calling the
listener.
