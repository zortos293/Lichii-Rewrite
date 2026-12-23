# Lichii desktop

The desktop uses a **fake core** in a separate `lichii-run` process. It can test launches and
settings, not run games. Use synthetic `.bin` files. The core checks only that the file is readable
and nonempty. All artwork is drawn locally.

## Try it on Linux

After [toolchain setup](../../AGENTS.md), run:

```sh
cmake --preset linux
cmake --build --preset linux --target lichii-desktop
build/linux/apps/desktop/lichii-desktop
```

The app opens a folder of generated samples. To use another folder, choose **Open folder** or
pass `--library /path/to/fixtures`. The library lists `.bin` files directly in that folder.

| Action | Keyboard |
| --- | --- |
| Search the library or settings | Ctrl+F |
| Select a file or setting | Up / Down |
| Start a test or edit the selected setting | Enter |
| Move between controls and activate a button | Tab / Shift+Tab, then Space |
| Close settings, stop the test or clear the library search | Esc |
| Open global settings | Ctrl+, |
| Choose a folder / refresh the library | Ctrl+O / F5 |

## Check an override

1. In **Settings**, search for `audio.volume`, enter `50` and save.
2. Return to the library. Select a file, choose **Game settings** and save a volume of `90`.
3. Start and stop the test. The desktop reports how many overrides the fake recorded. It does
   not apply them or produce audio. The timing shown in the editor comes from the settings catalog.
4. Choose **Use global** to remove the override. The editor shows `50` again.

The desktop uses `settings::Store` under `desktop-preview` in Qt's application config directory.
The preview has no title metadata. It keys each file's overrides by the first eight bytes of the
SHA-256 digest of its absolute UTF-8 path. Moving the file changes that key. This local key is not
a title ID: `Boot` sends zero. A real library will need the loader's title IDs instead.

## Check recovery

Run the app with either `--fake-crash` or `--fake-hang`. Start a test. The first option makes
the child exit with code 86 after the first synthetic frame. The second stops its heartbeat.
The launcher detects the hang after about five seconds and kills the child. Choose **Try again**
to start a fresh child without the fault. Closing the window during a test requests a stop first.

`Launch`, `Send`, `Poll` and `Close` run on a worker thread. The launcher reports process exits.
The desktop cancels applet requests by ID and requests an independent game window with handle
zero. The fake creates no game window. Keep `lichii-run` next to the desktop executable or in
the build tree's sibling `run` directory.

The offscreen tests exercise the QML controls, read the settings returned in the child's session
snapshot and check recovery from a load error, crash and hang:

```sh
cmake --build --preset linux --target test-apps-desktop-window lichii-desktop-ui_qmllint
ctest --preset linux -R apps/desktop/window
```
