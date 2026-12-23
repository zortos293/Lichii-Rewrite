# Host input

Create a `lichii::input::Hub` in the emulator process. Keep it alive longer than the drivers.
Create `Sdl` on the thread that pumps events and call `Pump()` there, even while the game is paused.
It initializes only SDL's gamepad subsystem. The window owner can also deliver keyboard, pointer and
touch events to `Hub` directly. Use USB keyboard usages, SDL mouse button numbers and normalized touch
coordinates. Call `ReleaseDesktop` on focus loss.

To scan for Joy-Con 2 and Switch 2 Pro controllers, keep the `std::jthread` returned by
`StartBluetooth(hub)`. Destroy it to stop discovery and join the controller workers. Windows uses
WinRT. Linux uses BlueZ when `pkg-config` finds `gio-2.0` at configure time (`libglib2.0-dev` on
Ubuntu). Other builds return a non-joinable thread and log that BLE is unavailable. Put the controller
in sync mode. The scanner ignores advertisements that name a paired host.

`Devices()` lists logical controllers. Pass their IDs to `Read` and `SetOutput` from any thread.
`Read` returns a snapshot with a steady-clock timestamp or no value after removal. Stick Y points up;
touch Y points down. Motion uses SDL axes and SI units. A full pad reports its battery and motion in
hand 0. A Joy-Con reports in its own hand (0 left, 1 right). For optical motion, pass the sequence
from the last `ReadMouse` back as the cursor; start each reader at zero. The first sample establishes
a baseline. Lift, landing and direction changes are separate samples.

`Pair(left, right)` hides both IDs and returns a new ID. `Split` or removal of a hand invalidates the
pair and restores the remaining physical IDs. Bindings stay on the physical devices. If both sticks
map to the same destination, the larger deflection wins. Output holds
the requested levels, not a hardware acknowledgement. SDL maps frequencies to heavy and light motors;
BLE sends two HD bands per actuator. Send zero amplitudes to stop.

## Mapping data

`Profile::Parse` starts from the defaults and returns the first bad line number on error.
`Serialize` returns text for storage. Apply it to a physical ID with `Hub::Configure`. For example:

```text
# Swap the east and south face buttons.
button a b
button b a
# Map Space to X and the middle mouse button to a stick press.
key 44 x
mouse 2 right_stick
# Stick: center X/Y, negative travel X/Y, positive travel X/Y, radial dead zone.
left 0.02 0 0.98 1 0.95 1 0.1
right 0 0 1 1 1 1 0.12
trigger 0.5
sensitivity 0.04
swap_sticks 0
```

Use `none` to clear a binding. `west`, `east`, `south` and `north` drive the left stick from keys
or mouse buttons. By default WASD moves, the mouse aims, J/K/I/U press B/A/X/Y, Q/E press L/R,
Enter/Backspace press plus/minus, arrows press the D-pad, and left/right clicks press ZR/ZL.
Gamepads use SDL's database and map by position, so the east button is A on every layout.
