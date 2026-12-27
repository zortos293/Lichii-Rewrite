# Guest HID

`service::InstallFamilies(registry)` installs `hid`. Open `sm:` after installation.
The libnx startup path sends `hid` 0 with a PID descriptor and an eight-byte applet resource
user ID, then command 0 on the returned `IAppletResource`. The second reply contains a
**copy** handle to a read-only 0x40000-byte U3 section. Map it with `Arena::MapShared` at
a host-compatible address. Use the same applet ID for configuration calls.

Repeated opens with the same process ID and applet ID share one resource. The registry tracks
up to 32 live resources. The last child session or domain object releases its sampler. A
remaining copy handle or mapping keeps the final bytes, not a live subscription. Use unique
process IDs, keep the registry through handle teardown and quiesce CPU access for map edits.

## Supply input

With no frontend, the first resource starts a registry-local clock that publishes disconnected
samples every 4 ms of host time, subject to host scheduling. This is a boot fallback, not a
guest clock. Two initial samples make history available even before the first tick.

For replay or live input, replace the default registration **before opening any sessions**:

```cpp
using namespace lichii::os;
service::InstallFamilies(registry);
auto publish = service::hid::RegisterFeed(registry);
input::Frame frame{};
frame.players[0] = {input::Style::FullKey, 1};
publish(frame);
```

Include `os/service/hid/register.hpp`. `publish` synchronously samples one complete frame
for all live resources in that registry. It replaces the host timer. Call once per guest
input tick, even if nothing changed, and stop while paused. Configuration changes also
publish the latest state immediately. Use a separate registry for each emulated system.

The composition layer must convert P8 snapshots into `os::input::Frame`. The OS does not
read the host hub. Use slots 0–7 for players, `handheld` with `Style::Handheld` for ID
0x20 and `Style::None` on disconnect. Select the style explicitly. Supply single Joy-Cons
upright. Scale calibrated stick coordinates to signed 16-bit values, positive right and up.
Map **by name**, not by casting P8 masks:

| Guest bits, low to high | Buttons |
| --- | --- |
| 0–7 | A, B, X, Y, left stick, right stick, L, R |
| 8–15 | ZL, ZR, Plus, Minus, Left, Up, Right, Down |
| 16–23 | Derived from sticks past ±0x4000, left/up/right/down per stick |
| 24–27 | Left SL, Left SR, Right SL, Right SR |

One optional contact uses 1280×720 guest pixels. It reports start, move and one release
sample. No pressure or contact timing is modeled.

## Joy-Con hold type

Command 120 takes a PID descriptor, the 64-bit applet resource user ID and a 64-bit
[hold type](https://switchbrew.org/wiki/HID_services#NpadJoyHoldType). Command 121 takes
the same descriptor and ID and returns the 64-bit value. Each live resource starts vertical
(0). The sampler publishes the setting in `NpadCondition` at `0x3e200`, even before activation.
Other values than 0 and 1 return `InvalidEnumValue` without publishing a sample. This is
the emulator's invalid-enum policy, not a measured console result.

Horizontal (1) changes the properties and footer of single Joy-Cons without changing style.
Only their [SystemExt history](https://github.com/switchbrew/libnx/blob/e7117a7903db3a80f017828fe3dd46b7eac539be/nx/include/switch/services/hid.h#L228-L234)
rotates. The left half turns counterclockwise and the right half clockwise. Face positions
map to ABXY and SL/SR replace L/R. ZL/ZR drop out. Each stick stays on its own side.
The JoyLeft and JoyRight histories retain the raw inputs. The exact button mapping, stick
placement and metadata have not been checked on hardware.

## Coverage

`hid.test.cpp` uses a synthetic thread and core set, real CMIF messages, U1 delivery and
U3 mappings. It checks the startup path, domains, lifetime, style events and synthetic
recorded frames. It adapts [Amberlith's hid case](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_service.c#L2875-L2938)
and requires all 70 histories to have doubled stamps and consecutive samples. It does not
execute an NRO, issue SVCs or connect a device.

Commands 0, 11, 100–104, 106, 108, 109, 120 and 121 and `IAppletResource` 0 are served. Revision 109
uses the same five standard styles as 103. No revision-specific extensions, motion,
vibration, physical LEDs, pairing, battery, palette or `hid:sys` implementation is claimed.
Other commands retain U0's counted missing-command or explicit stub policy.

Sources: [ScarletNX sampling](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/hle/services/hid.c),
[offsets](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/hle/services/hid_layout.h),
[Lichii resource limit](https://github.com/zortos293/lichii/blob/ce9a6ca748bb841702f7b91dbaad85fc187c6cb6/src/hid_core/resources/applet_resource.h#L31),
[result codes](https://github.com/zortos293/lichii/blob/ce9a6ca748bb841702f7b91dbaad85fc187c6cb6/src/hid_core/hid_result.h),
[libnx client](https://github.com/switchbrew/libnx/blob/846b36ed45ee65afaafc683edc77cb115b58c689/nx/source/services/hid.c)
and [pad setup](https://github.com/switchbrew/libnx/blob/846b36ed45ee65afaafc683edc77cb115b58c689/nx/source/runtime/pad.c).
