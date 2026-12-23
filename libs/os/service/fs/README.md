# Filesystem IPC

`service::InstallFamilies(registry)` installs `fsp-srv` with an empty, memory-only SD card.
To supply content, call `service::fs::Register` **after** installation and **before**
opening any sessions. Use one registry per application. Include `os/service/fs/register.hpp`.

```cpp
auto card = os::fs::vfs::Volume::Card();
os::service::fs::Register(registry, {
    .sd = card,
    .save_root = save_directory,
    .user = local_uid,
    .romfs = plain_image,
});
```

- **SD:** `Volume` stores up to 128 MiB and 4,096 entries, excluding `/`. Create parents
  first with `Create(path, Kind::Directory)`, then `Create(path, Kind::File, size)`.
  `Open(path, 2)` returns a writable `File` and `Open(path, 1)` a readable one. Check the
  expected result, then `(*file)->Write(offset, bytes)` or `(*file)->Read(offset, bytes, count)`.
  `Size()` returns a signed byte count. Paths start with `/`, with no drive, backslash,
  empty component or dot segment. The limits are 255 bytes per name and 768 per path.
  The Amberlith runner should seed only `/amberlith/mode` and export only
  `/amberlith/runs/21c75b5/report.jsonl` to its dedicated host root. Neither a file flush
  nor a card commit copies any paths to the host.
- **Temporary storage:** commands 51 and 53 accept temporary space (3), temporary type
  (4), a zero UID and the current program. Each program gets a separate in-memory
  volume with the SD limits. Closing every mount or committing does not clear it.
  Create a fresh registry for each launch, even when reusing the SD card.
- **Game data:** pass a shared, immutable vector of *plain* RomFS bytes or a `RomFs` with
  a byte length and an exact positional reader for commands 200 and 201. The reader must
  support concurrent reads. A short or failed read clears the requested bytes and returns
  `ReadUnpermitted`. The [CLI](../../../../apps/run/README.md#plain-application-data) can
  supply a private directory snapshot. For a small NUP selected by the loader, include
  `os/fs/vfs/romfs.hpp`,
  check that `package.romfs` exists and use `os::fs::vfs::BuildRomFs(nup, *package.romfs)`.
  Keep the U5 input alive through this call. It checks each extracted member and builds
  the directory, file and name hash tables. The materialized file partition, including
  alignment and header, is limited to 128 MiB and the tree to 65,536 nodes. No package
  selection, protected inputs, updates, streaming decompression or filesystem-by-path
  view of RomFS here.
- **Account saves:** supply an existing, trusted, private directory, a nonzero 16-byte
  local UID and a nonzero `ProcessInfo::program_id`. Commands 51 and 53 accept only user
  space, account type, primary rank, index zero, the configured user and this program
  (or program zero for current). They share a single working tree. The read-only
  interface cannot mutate or commit. Opening creates an empty working tree if the
  snapshot is absent. The last mount or file closing discards uncommitted changes.

## File timestamps

`IFileSystem::GetFileTimeStampRaw` (14) returns creation, modification and access times
in POSIX seconds, followed by a validity byte. Creation sets all three. A nonempty write
or a change in size updates modification time. Reading file data updates access time.
Renaming an entry keeps its times. The service samples the registered `time:u` user
clock before taking the volume lock. It does not open a guest handle.

Timestamps live in the working tree. Entries seeded without a clock or restored from
the version 1 save format have no creation time. Command 14 returns zeroes with
`is_valid` clear for those entries. Missing paths return `PathNotFound`.

## Save publication and recovery

Guest paths never name host files. The program and UID select one `.save` file and an
exclusive `.lock` in the supplied directory. The lock lasts as long as the mounted tree.
File writes go directly into that tree, so flush has no buffered data to drain. Close
all writable files before `IFileSystem::Commit`. The service writes a complete versioned
snapshot to a sibling `.next`, flushes and closes it, then replaces `.save`. POSIX uses
`fsync`, `rename` and a directory `fsync`; Windows uses `FlushFileBuffers` and
`MoveFileExW` with replacement and write-through. A failure after replacement can
mean that the new state is visible but durability was not confirmed.

On reopen the owner discards an abandoned stage and loads only `.save`. A malformed
snapshot fails the mount. The format starts with `LSV` and byte `1`, then the little-endian
32-bit entry count. Each entry holds two 32-bit lengths, path bytes, then file bytes;
the file length `0xffffffff` indicates a directory. Entries are in path order. The limits
match SD. There is no multi-save transaction, host directory passthrough or save import.

## Verification

After building, run `ctest --preset linux -R 'os/fs/vfs|os/service/fs' -V`.
The IPC tests use strict missing-command refusals, the guest arena, memory pins, TLS,
the service manager and generated CMIF dispatch. A synthetic thread substitutes for
guest execution. Two domain sessions open SD on cloned handles around a `time:u` lookup;
this tests the filesystem calls, not clock setup. A separate session fixture adapts
the 13 specification checks in [Amberlith's filesystem suite](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_fs.c).
It is not an NRO run or a hardware comparison. The game-data fixture is an original
plain NUP containing three bytes. No SDK hooks are used.

The Linux recovery test kills a separate writer at eight commit boundaries. Each case
uses a new disposable root, verifies both files after reopening, then publishes and
reopens another generation. It tests process death, not a power cut or failed hardware.
Unserved commands use `@todo` so the IPC runtime names and counts them and returns
`UnknownMethodId` under `MissingCommands::Refuse`.

Sources: [Lichii filesystem layouts](https://github.com/zortos293/lichii/tree/ce9a6ca748bb841702f7b91dbaad85fc187c6cb6/src/core/file_sys),
[ScarletNX IPC tests](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/tests/ipc_message.c),
[Amberlith startup](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/hooks.c),
[Amberlith service cases](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_service.c),
[libnx temporary storage request](https://github.com/switchbrew/libnx/blob/7644c9b26099aa2d2145bc72a21ee24190e92085/nx/source/services/fs.c#L759-L769),
[libnx timestamp layout](https://github.com/switchbrew/libnx/blob/7644c9b26099aa2d2145bc72a21ee24190e92085/nx/include/switch/services/fs.h#L137-L143).
