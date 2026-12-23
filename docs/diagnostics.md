# Local diagnostics for the P3 test core

The test harness uses the session C API with a synthetic file. It does not start a game, read the
desktop, or use a renderer. Every PNG shows a **TEST** pattern. The desktop and `lichii-run` do
not start a server.

## Check compatibility

Build the Linux preset first. From the repository root, run:

```sh
ctest --preset linux -R debug
python3 -I tests/debug/check.py --legacy ../lichii/tools/nx2 build/linux/tests/debug/test-debug-fixture
```

The second command needs a checkout of [Lichii at 5946335](https://github.com/zortos293/lichii/tree/594633570716b0b4fe34a395952b26990382266e/tools/nx2).
It runs the original `debug_mcp.py` and `bundle_index.py` without edits. Both tests use temporary
directories and delete the files at the end.

## Connect a local client

To keep the files, run the test program in an empty directory. It expects `synthetic.bin` in that
directory and writes `lichii-bug-fixture.zip` there on exit.

```sh
fixture="$PWD/build/linux/tests/debug/test-debug-fixture"
mkdir -p build/linux/debug-example
cd build/linux/debug-example
printf 'P3 test' > synthetic.bin
"$fixture" --listen
```

Without `--listen` the program prints `off` and opens no socket. With it, the program prints the
port chosen by the OS. In another terminal, set `port` to that number and run:

```sh
python3 -I ../lichii/tools/nx2/debug_mcp.py --server "127.0.0.1:$port" --call '{"method":"status"}'
python3 -I ../lichii/tools/nx2/debug_mcp.py --server "127.0.0.1:$port" --call '{"method":"log_tail"}'
python3 -I ../lichii/tools/nx2/debug_mcp.py --server "127.0.0.1:$port" --call '{"method":"screenshot"}' --out test.png
```

Press Enter in the first terminal to end the session and write the bundle. No request can write a
file on the server. The server has no authentication: other local processes can read the synthetic
data while it runs. Do not forward the port.

## What the library exposes

Use one `debug::FixtureDiagnostics` per test session. Pass decoded frontend events to `Observe`.
`Listen(port)` is optional and accepts only a port, not a host. It binds IPv4 `127.0.0.1` and
checks the peer address. Destroying the object stops the worker. It handles one client at a time,
with one JSON object per line (4096 bytes including newline) and a three-second read or write deadline.

| Method | Result |
|---|---|
| `status` | State and count of `FrameStats` events. The fake emits one per frame. FPS uses events in the preceding `fps_window_ms` (default 500, max 5000). |
| `log_tail` | Up to 256 synthetic lifecycle lines. `limit` selects the newest matches. Pass `next` as `after` to page forward. `contains` filters the lines. |
| `screenshot` | Waits for the next frame event, then generates a 16:9 PNG. `height` defaults to 720 (144–2160). `timeout_s` defaults to 5 (1–30). |

All other methods fail. Requests never reach the session command channel.

`Bundle(keys)` returns ZIP bytes to the caller, independently of `Listen`. It writes the
[v1 layout](https://github.com/zortos293/lichii/blob/594633570716b0b4fe34a395952b26990382266e/docs/nx2/bug-bundle.md)
with `synthetic: true`, `trigger: "fixture"`, and caller-supplied synthetic `module_keys` and
`shader_keys`. It records the last 600 frame intervals, lifecycle lines, and the final snapshot's
program ID and played time when available. It omits raw settings, paths, free text, system details
and GPU captures. With no frames, the bundle reports why there is no PNG.

The fake supplies neither pixels nor a total frame count. A real session needs a separate readback
source, present counter, reviewed log and settings filters, and cache identities. The launcher owns
process exit reasons. A frontend must request consent and choose a local destination before it saves
a report.

The protocol follows the GPL-3.0-or-later Lichii debugger. The library uses
[JSON for Modern C++](https://github.com/nlohmann/json/blob/v3.12.0/LICENSE.MIT) for the wire format
and [miniz](https://github.com/richgel999/miniz/blob/3.1.1/LICENSE) for PNG and ZIP encoding.
