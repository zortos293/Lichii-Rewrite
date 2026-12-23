# lichii-run

`lichii-run` runs a **fake core**. It checks that the input is a readable, nonempty file. It does not
parse a game, run code or draw anything. Use synthetic input.

```sh
printf 'fixture' > sample.bin
build/linux/apps/run/lichii-run --frames 3 --set audio.volume=80 --result result.json sample.bin
```

The default is one frame with a 10-second deadline. `--frames N` counts `FrameStats` events, one per
fake frame. `--timeout-ms N` sets the deadline. The runner cancels applets by ID. Each `--set KEY=VALUE`
sends a session override before boot. The fake core records the last value for each key in the snapshot;
it does not validate against a settings catalog or change any files.

The runner prints one JSON object to stdout. `--result FILE` also writes it to a file. The exit codes
are 0 for completion, 1 for a load, session or output failure, 2 for bad arguments, 3 for an unexpected
child exit and 4 for a timeout. `child_code` is the child exit code or signal number.

`--fake-crash` exits the fake core with code 86 after its first frame. `--fake-hang` stops the worker
from responding. `--in-process` skips the child for debugging. In that mode a crash ends the runner
itself, so it cannot write a result. The fake hang is interruptible on destruction.

## Frontend integration

Use `lichii::session::Launch(path_to_lichii_run, host)` from `session/transport/launcher.hpp`. A client
that also links `session/core` can use `InProcess(host)`. `Send` takes one encoded message from
[the session contract](../../docs/session.md) and returns the emulator's `LxStatus`. The host callback
may send a reply. Keep it short and call `Close` from outside the callback.

`Launch`, `Send` and `Close` are synchronous. Run them on a frontend worker, not the UI thread.
On Windows send `LX_SURFACE_OWN_WINDOW` with a zero handle for an independent game window.
Android native window and Metal layer pointers are local-only: the launcher refuses both kinds before
writing to the pipe. The contract has no cross-process Android surface transfer.

`Poll` returns an exit reason once the child exits. After `State{Ended}`, or to stop early, call
`Close` to release the session and join the callback thread. Destruction does the same. A hard crash
or a killed worker cannot send a final snapshot. Process failures come from `Poll` or `Close`, not a
fabricated `Fatal` event.

The private `--session` command uses three inherited streams: requests, replies and events. The peers
first exchange a little-endian `u32` API version. Each request gets a little-endian `LxStatus` reply.
Request and event bytes match the in-process messages. A zero length is transport control, not a
session message: shutdown on the request stream and a worker heartbeat on the event stream.
