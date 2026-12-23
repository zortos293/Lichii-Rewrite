# Lichii desktop

The desktop runs plain AArch64 `.nro` homebrew in a separate `lichii-run` process.
Supported NVN guests present in a separate window. The landscape in the library is local artwork.

## Run homebrew on Linux

After [toolchain setup](../../AGENTS.md), run:

```sh
cmake --preset linux
cmake --build --preset linux --target lichii-desktop
build/linux/apps/desktop/lichii-desktop --library /path/to/homebrew
```

Or choose **Open folder** in the app. The library lists files directly in that folder.
Select a file and choose **Start**. The desktop waits for the child to confirm real execution
before it sends settings and boots the file. It never retries with a fake core. Keep `lichii-run`
next to the desktop executable or in the build tree's sibling `run` directory.

The worker reports when the guest starts, even if it presents no frames. The detail panel
shows the name from the NACP and the start of the build ID when available. **Stop** ends a
running guest. After a fault, **Try again** starts a new child. Closing the window requests
a stop and waits for any settings save.

On X11, the desktop opens a fixed 1280 × 720 window before boot and keeps it alive until
the worker exits. The window says **Waiting for guest video…** until an NVN guest attaches
its display. The display starts black before the first frame. Homebrew without video can keep
running without presenting a frame. Press **Esc** in the video window or close it to
stop the guest. On Wayland and Windows the worker creates its own window on graphics startup.
The desktop sets the surface once per launch. It does not replace or resize it during play.

| Action | Keyboard |
| --- | --- |
| Search the library or settings | Ctrl+F |
| Select a file or setting | Up / Down |
| Start the selected file or edit a setting | Enter |
| Move between controls and activate a button | Tab / Shift+Tab, then Space |
| Close settings, stop homebrew or clear the library search | Esc |
| Open global settings | Ctrl+, |
| Choose a folder / refresh the library | Ctrl+O / F5 |

## Settings

**Settings** changes global defaults. **Game settings** saves overrides for the selected file.
Choose **Use global** to remove an override. The desktop keeps its existing `desktop-preview`
store in Qt's application config directory. NROs have no selectable title ID. The first eight
bytes of the SHA-256 digest of the absolute UTF-8 path identify the settings file, not the guest.
Moving the file changes that key. `Boot` always sends title ID zero for an NRO.

Homebrew uses `core.memory`, `audio.engine`, `audio.output_device`, `audio.volume`, `audio.muted`
and `audio.sound` on the next launch. Memory selects a guest memory configuration, not a
guaranteed heap size. Auto and SDL3 try the selected playback device. Null, unsupported Cubeb
and unavailable devices leave the guest running without host output. Surround uses stereo.
**Saved only** settings stay in the store and are not sent to the guest.

## Check the public Amberlith OS suite

Use the [pinned public NRO](../../tests/amberlith/README.md) in a folder of its own.
Use a new output file in a private directory. Open the app and choose **Start**.

```sh
build/linux/apps/desktop/lichii-desktop --library /path/to/amberlith \
    --amberlith-os /path/to/new-report.jsonl
python3 tests/amberlith/amberlith.py compare --group os /path/to/new-report.jsonl
```

This opt-in check runs without a video window. It sends `quick notime cpu fs kernel service`
to a bounded in-memory card.
The worker can resume the pinned guest from its journal after a fault. The app allows
15 minutes across all launches. It publishes a new report only after the worker verifies
completion and exits normally. A saved report is not a passing comparison. An ordinary
launch does not request a card, retry faults or export a report.

## Test the desktop

`--fake` opens the generated `.bin` samples. `--fake-crash` and `--fake-hang` also select the
fake backend. On the first test they make the worker exit with code 86 or stop its heartbeat.
The desktop can relaunch after either failure. These tests record settings and synthesize
frames without executing a guest.

The offscreen suite also runs synthetic NROs in real child processes. It checks exit, stop,
breakpoint recovery, invalid input, settings isolation, guest `GetInfo` and report rejection.
The Linux surface test uses Xvfb and lavapipe to check the blank display, red frame and
relaunch behavior of the synthetic [NVN window fixture](../../tests/session-gpu/window.guest.cpp).

```sh
cmake --build --preset linux --target test-apps-desktop-window test-apps-desktop-contracts \
    test-apps-desktop-surface lichii-desktop-ui_qmllint
ctest --preset linux -R apps/desktop
```
