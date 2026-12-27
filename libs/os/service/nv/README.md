# Switch 1 nvdrv IPC

`InstallFamilies` installs the generated `nvdrv`, `nvdrv:a`, `nvdrv:s` and `nvdrv:t`
services. Each open service has its own driver. Control clones share it. Initialize
with the current process and a page-aligned transfer memory handle from that process.
The service keeps the transfer object after the client closes its handle. Clear the
process handle table during teardown. `SetAruid` binds the client ID. The graphics
firmware margin setting is recorded only: there is no firmware allocator.

Each registry assigns non-reused nvmap IDs across its drivers. A driver can only
operate on its own handles. VI resolves IDs for the same process object, never by
the PID in a parcel. The last `Free` or teardown of the driver invalidates the ID.
Opening a new driver at the same guest address cannot revive a stale slot.

Three virtual devices open. Nothing opens a host device or forwards a host ioctl.

| Device | Supported requests |
| --- | --- |
| `/dev/nvmap` | Create, FromId, Alloc, Free, Param, GetId |
| `/dev/nvhost-ctrl-gpu` | Zcull context size, TPC masks including Ioctl3, copied events 1–3 |
| `/dev/nvhost-ctrl` | EventRegister, EventUnregister, QueryEvent for registered slots 0–63 |

`/dev/nvhost-ctrl` owns a separate table per descriptor. Registration creates an
unsignaled event. Query by slot or `0x10000000 | slot` copies the same event.
Replacing or unregistering a slot and closing the descriptor drop the driver's
reference, not the client's copies. There is no syncpoint source. Waits and
increments report unimplemented, never completion. libnx opens this device for
CPU framebuffers even when there are no fences to wait on.

Nvmap `Alloc` requires a nonzero, 4 KiB-aligned guest address and read/write access
to the entire range. The allocation alignment is separate: `Alloc` raises it to
at least 4 KiB, checks that it is a power of two and stores it for `Param`.
For example, libnx requests 128 KiB alignment for a framebuffer backed by
4 KiB-aligned memory.

`Alloc` stores only metadata. It does not pin a mapping for GPU work. Any later
consumer must validate and pin the range again. The last `Free` returns backing
information. Control events are per descriptor and have no
fault producer. Ioctl2, channel submission, media and other devices are unsupported.
The NvError word is distinct from an IPC failure. Invalid mapped buffers fail at the
kernel boundary before the service runs.

Run `ctest --preset linux -R libs/os/service/nv`. Inputs are synthetic, including the
kernel transfer object. The tests use real guest memory and checked pins, not a GPU,
game, guest driver or firmware.

## Sources

- [ScarletNX nvdrv.c and adjacent ioctl definitions](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/hle/services/nvdrv.c)
- [libnx framebuffer allocation](https://github.com/switchbrew/libnx/blob/dbcc1beafc6b47b5ffbeb8ba82463a7d45da40bb/nx/source/display/framebuffer.c#L79-L101)
  and [nvMapCreate validation](https://github.com/switchbrew/libnx/blob/dbcc1beafc6b47b5ffbeb8ba82463a7d45da40bb/nx/source/nvidia/map.c#L32-L56).
- [Lichii initialization and NvResult handling](https://github.com/zortos293/lichii/blob/ce9a6ca748bb841702f7b91dbaad85fc187c6cb6/src/core/hle/service/nvdrv/nvdrv_interface.cpp)
- [Lichii host control event lifetime](https://github.com/zortos293/lichii/blob/6e06948ab8769de865f0a9b408e7756a54e9ed9c/src/core/hle/service/nvdrv/devices/nvhost_ctrl.cpp#L261-L286),
  [libnx fence client](https://github.com/switchbrew/libnx/blob/dbcc1beafc6b47b5ffbeb8ba82463a7d45da40bb/nx/source/nvidia/fence.c)
  and [ioctl layouts](https://github.com/switchbrew/libnx/blob/dbcc1beafc6b47b5ffbeb8ba82463a7d45da40bb/nx/source/nvidia/ioctl/nvhost-ctrl.c).
- [libnx client](https://github.com/switchbrew/libnx/blob/846b36ed45ee65afaafc683edc77cb115b58c689/nx/source/services/nv.c)
  and [nvmap](https://github.com/switchbrew/libnx/blob/846b36ed45ee65afaafc683edc77cb115b58c689/nx/source/nvidia/ioctl/nvmap.c).
  See the [libnx notice](../vi/README.md#sources).
