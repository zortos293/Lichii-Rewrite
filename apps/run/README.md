# lichii-run

`--until-exit` runs a plain AArch64 homebrew NRO or an explicit ExeFS directory on the guest backend.
The default and `--frames`
run a **fake core** for launcher tests. It checks that the input is a readable, nonempty file.
It does not parse a game, run code or draw anything.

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
child exit and 4 for a timeout. `child_code` is the child exit code or signal number. Every result,
including a failed run, has `"core":"fake"` or `"core":"real"`. Only a worker that confirms a real
backend can set `real`. Bad arguments stop before the run and do not write a result.

`--fake-crash` exits the fake core with code 86 after its first frame. `--fake-hang` stops the worker
from responding. `--in-process` skips the child for debugging. In that mode a crash ends the runner
itself, so it cannot write a result. The fake hang is interruptible on destruction.

## Run until guest exit

`--until-exit` waits for the session snapshot and `Ended`, even if the guest presents no frames.
It cannot be combined with `--frames`. The deadline and the child heartbeat still apply. The
NRO path rejects `--set`. A malformed NRO or guest CPU fault returns code 1, with `core`
set to `real`. The launcher does not retry on the fake backend.

If an NRO includes a plain RomFS in its ASET section, the guest can read it through
`OpenDataStorageByCurrentProcess`. The session uses the original NRO snapshot, not a host
directory. An absent RomFS returns `TargetNotFound`. Invalid asset ranges or a malformed
RomFS layout fail the load.

`--until-exit --fake-exit` simulates a normal exit before the first frame. It never writes a guest
report. `--fake-hang` and `--fake-crash` also select the fake backend and act after the first
synthetic frame.

### NVN presentation

```sh
lichii-run --until-exit --windowed example.nro
lichii-run --until-exit --windowed --exefs ./exefs
```

Real runs start headless unless you specify `--windowed`. This asks the worker to open a
1280 × 720 game window for an image with an `nvnBootstrapLoader` export. Linux tries Wayland,
then X11. Windows uses Win32. The guest still needs to open VI and present through NVN.
For real runs, `frames` counts guest presentations acknowledged by VI across all launches.
Two host blits for a single interval-two presentation count as one frame. Headless runs count
zero. The worker sends the total when it stops, even after a guest error. A killed worker
cannot send the total. The fake core still counts `FrameStats` events.

A missing export, unavailable display or window closed before guest exit fails the run.
The worker does not retry headless or export an incomplete report. A journal relaunch opens
a new window under the original deadline. `--windowed` does not enable desktop audio, input
or settings, and cannot be combined with `--frames` or a fake core.

### Plain ExeFS

```sh
lichii-run --until-exit --exefs ./exefs --set 'core.memory="gib6"' --result session.json
```

Point `--exefs` at a trusted, unchanging directory containing `main.npdm`, `main` and optionally
`rtld`, `subsdk0` through `subsdk9` and `sdk`. Use exactly those names, regular files only, no links
or other entries. The worker reads at most 32 KiB of metadata, 256 MiB per module and 512 MiB in
total. The [plain loader](../../libs/os/loader/README.md) accepts unsigned synthetic A64 metadata
only. The worker does not modify the input. If specified, `--result` must name a new file outside
the directory. Do not combine `--exefs` with a positional file, `--sdmc`, `--frames` or simulation.

Execution starts at `rtld` if present, otherwise `main`. The guest handles relocations. The worker
uses the metadata's program ID, priority, core, address space and stack. The only accepted setting
is `core.memory`, a TOML string (`auto`, `gib4`, `gib6`, `gib8`, `gib10` or `gib12`). Once loaded,
the JSON includes `title_id` as 16 hexadecimal digits and the full hexadecimal `build_ids` with
`main` first, then the other modules in load order. No ExeFS fault triggers a journal restart.

### Plain application data

```sh
lichii-run --until-exit --exefs ./exefs --romfs ./data.romfs
lichii-run --until-exit --exefs ./exefs --romfs-dir ./romfs --timeout-ms 120000
```

`--romfs FILE` is optional and only works with `--exefs`. Use a trusted, unchanging, plain RomFS
image outside the ExeFS directory. The worker reads one regular file with no links, up to 128 MiB
including metadata. It checks the 0x50-byte header, data before the four ordered tables, table and
record bounds, the root record, names up to 255 bytes, file extents and at most 65,536 records.
It does not follow directory links or verify hash chains. Missing or invalid input fails the load
before guest entry. Use a separate new path for `--result`.

Use `--romfs-dir DIR` **instead of** `--romfs FILE` for a plain directory. This CLI option does
not change the ExeFS requirements. Point it at the root of the data tree, not its parent. Keep
`--result` outside both directories. Use trusted local inputs and keep them unchanged during
loading. The worker opens each component relative to an open directory and rejects symbolic
links, Windows reparse points, multiply linked files and special files. On Windows use a local
drive or a relative path without `..`. Names retain the bytes returned by the host (UTF-8 on
Windows), including case and spaces. A component cannot contain `/`, `\` or `:`. The limits are
255 bytes per name, 64 nested directories, 65,536 entries including the root, and 64 GiB for the
generated image including alignment and tables.

Each launch builds a private snapshot before guest entry. Allow enough temporary space for the
data and tables and include both copy and flush time in `--timeout-ms` (the default is 10 seconds).
The worker copies in 256 KiB chunks, skips all-zero chunks, and keeps an index in memory.
It sends heartbeats while the final flush is pending. A failed copy or flush aborts the launch. The
temporary file is anonymous on POSIX and exclusive with delete-on-close on Windows. A RAM-backed
temporary filesystem uses system memory for its contents. The snapshot is immutable after
loading, not an atomic snapshot of concurrent host edits.

The guest sees only the immutable bytes through `fsp-srv` commands 200 (current process) and
201 (matching program ID). A different ID or no mount returns `TargetNotFound`. The worker
does not search for a companion file, share a host directory or reuse data on the next launch.
The virtual SD card remains empty at startup. `--sdmc` stays separate.

Build `lichii-run`, `session-exefs` and `session-romfs`, then run
`ctest --preset linux -R 'tests/session/(exefs|romfs)'`. The two synthetic A64 applications check
CPU entry and SVCs across four modules, and read the image through IPC across two modules.
`tests/session/romfs_directory` checks generated metadata, padding, nested names, a sparse
file (over 4 GiB on Linux), denied writes and invalid ranges.

### Amberlith

For the [pinned Amberlith suite](https://github.com/scarletnx/amberlith/tree/21c75b5ff574a4b7c596721ba36cef27c5da12e2),
use a fresh, trusted test directory. Keep `--result` outside it.

```sh
mkdir -p sdmc/amberlith
printf 'quick notime cpu fs kernel service\n' > sdmc/amberlith/mode
lichii-run --until-exit --sdmc sdmc --timeout-ms 900000 --result session.json amberlith.nro
```

`--sdmc DIR` requires `--until-exit`. The CLI imports only `amberlith/mode`, a regular file of
1 to 1,024 bytes. Do not use links, pre-create `amberlith/runs`, or modify the directory during
a run. The worker passes a 128 MiB virtual card to `fsp-srv` for plain IPC. It receives the mode
bytes, never the directory path. No SDK hooks are enabled. After a successful real session the
CLI exports only `amberlith/runs/21c75b5/report.jsonl`, up to 32 MiB. A missing, empty or oversized
report fails the run. Accept a result only if the command and JSON exit codes are zero, `core` is
`real` and the fresh guest report passes validation.

Only the pinned Amberlith NRO can resume after a guest CPU fault. The worker keeps the original
NRO bytes and the same virtual card. It creates a new process and service registry for each
attempt. The guest reads its own journal, marks the interrupted case and resumes. The launcher
does not edit the report or add a ban. `relaunches` in the session result counts these retries.

In addition to the [test driver modes](../../tests/amberlith/README.md), these exact mode files
support journal recovery. Use one line per fresh card, with or without a final LF.

```text
quick notime cpu audio
quick notime cpu music
quick notime cpu clocks
quick notime cpu display
quick notime cpu video
quick notime cpu graphics
quick costboth notime cpu
quick notime cpu service skip=ldn skip=bsd-local skip=set-sys skip=time-perm
```

Do not combine these selections or change the exclusions. The worker matches the
[guest's run key](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/mode.c#L1005-L1112)
on each relaunch. These are CLI runs, not new comparator groups. Check the guest's case rows
and final summary even when the CLI exits successfully.

All launches share the original deadline. The worker stops at 16 relaunches, a repeated case,
an unchanged or invalid journal, a changed mode, or a fault outside a recorded case. A timeout,
host crash or normal exit never triggers a retry. The journal and crash list stay on the virtual
card. The CLI exports the report only after normal completion with a matching journal footer.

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
