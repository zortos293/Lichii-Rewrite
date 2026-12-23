# Desktop controller check

```sh
cmake --preset linux
cmake --build --preset linux --target test-tests-session-input-controllers
ctest --preset linux -R tests/session-input
```

The test builds `reader.s` as a synthetic A64 NRO. It opens `sm:` and `hid`, creates
an applet resource, maps the shared-memory copy handle read-only and activates npad.
It reads the first FullKey ring at `0x9a28` and checks both stamps around each read.
See the [HID layout and commands](../../libs/os/service/hid/README.md).

An SDL virtual gamepad lives in the same process as `RunWorker`, not in the frontend.
The desktop selection starts the [host driver](../../libs/host/input/README.md) on
the worker's main thread. The reader expects A, ZR, left stick up and right stick
left, then a neutral connected sample and a disconnected slot. Another run stops
while held. After release, a fresh worker must read neutral samples with advancing
sequence numbers. The headless selection must see no controller even with the
virtual buttons held. A separate `lichii-run` child checks heartbeat and pipe
shutdown without injecting a device across processes.

The worker samples `Hub::Read` after each SDL pump. Physical IDs keep their player
slots until removal. A new logical controller takes the lowest free slot, up to
eight. The hub applies its default profile and calibration. This path does not
load saved mappings, pair Joy-Cons, start Bluetooth discovery or route vibration.
Headless CLI and desktop verification use the disconnected HID clock.

The hub also has keyboard and mouse bindings. The worker has no SDL input window
for them. The Qt frontend does not forward them, and the session refuses `KeyInput`
and `TouchInput`. The desktop pseudo-device does not occupy a guest player slot.
