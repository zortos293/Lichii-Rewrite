# Switch 1 nvdrv IPC

`InstallFamilies` installs the generated `nvdrv`, `nvdrv:a`, `nvdrv:s` and `nvdrv:t`
services. Each open service has its own driver. Control clones share it. Initialize
with the current process and a page-aligned transfer memory handle from that process.
The service keeps the transfer object after the client closes its handle. Clear the
process handle table during teardown. `SetAruid` binds the client ID. The graphics
firmware margin setting is recorded only: there is no firmware allocator.

Only two virtual devices open. Nothing opens a host device or forwards a host ioctl.

| Device | Supported requests |
| --- | --- |
| `/dev/nvmap` | Create, FromId, Alloc, Free, Param, GetId |
| `/dev/nvhost-ctrl-gpu` | Zcull context size, TPC masks including Ioctl3, copied events 1–3 |

`Alloc` checks the guest range and stores only metadata. It does not pin a mapping
for GPU work. Any later consumer must validate and pin the range again. The last
`Free` returns backing information. Control events are per descriptor and have no
fault producer. Ioctl2, channel submission, media and other devices are unsupported.
The NvError word is distinct from an IPC failure. Invalid mapped buffers fail at the
kernel boundary before the service runs.

Run `ctest --preset linux -R libs/os/service/nv`. Inputs are synthetic, including the
kernel transfer object. The tests use real guest memory and checked pins, not a GPU,
game, guest driver or firmware.

## Sources

- [ScarletNX nvdrv.c and adjacent ioctl definitions](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/hle/services/nvdrv.c)
- [Lichii initialization and NvResult handling](https://github.com/zortos293/lichii/blob/ce9a6ca748bb841702f7b91dbaad85fc187c6cb6/src/core/hle/service/nvdrv/nvdrv_interface.cpp)
- [libnx client](https://github.com/switchbrew/libnx/blob/846b36ed45ee65afaafc683edc77cb115b58c689/nx/source/services/nv.c)
  and [nvmap](https://github.com/switchbrew/libnx/blob/846b36ed45ee65afaafc683edc77cb115b58c689/nx/source/nvidia/ioctl/nvmap.c).
  See the [libnx notice](../vi/README.md#sources).
