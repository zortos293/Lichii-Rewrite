# Plain A64 program loading

Link `os/loader`. The entry points in `os/loader/loader.hpp` take already-readable bytes.
They do not open paths, authenticate signatures, handle protected inputs or start threads.

| Input | Entry point |
|---|---|
| Homebrew NRO | `InspectNro` returns original metadata and borrowed ASET icon, NACP and RomFS spans. `LoadNro` maps the program, not its assets. |
| Standalone NSO and synthetic NPDM | `InspectNso` reads the original build ID and program metadata without decompressing code. `LoadNso` loads the pair. |
| Plain ExeFS | Pass the `File` list from `fs::container::OpenNsp` or the VFS to `LoadExeFs`. It needs `main` and `main.npdm`. Order is `rtld`, `main`, `subsdk0` through `subsdk9`, `sdk`, skipping absent modules. Execution starts at the first module. |
| Plain NUP | Call `fs::container::OpenNup` once. Pass the result and the selected base package index to `LoadNup`. It checks member digests, the NPDM file or TLV, agreement if both are present, and the package title ID against ACI0. Keep the package for its metadata and U6's RomFS builder. |

Keep input bytes alive and immutable through the call and while using borrowed views. A successful
load owns its memory and does not borrow the source. Inspection checks layout, not segment
digests or decompression. Map errors discard the whole new arena.

## Launch and identity

1. Match profiles on `title.process.program_id` and all 32 bytes of `title.main_build_id`.
   `Options::patch` gets that original identity, the module name and build ID, and a writable
   staging span for the page-padded text. Return false to cancel. Do not keep this span.
2. Call `loaded.CreateProcess(process_id, cache_directory)` once. This uses `Loaded::Config()`
   to create the CPU, moves the arena and its limits into the kernel process and attaches the CPU.
   `Config()` borrows `images` and their absolute entry arrays. Each module's `executable`
   points into the final RX mapping. Pass `std::as_bytes(module.executable)` to
   `mods::IdentifyModule`. Its size includes text padding, not adjacent read-only data.
   Later dynamic `Map`, `Unmap`, cache reuse and invalidation belong to the CPU layer.
3. Keep the returned `Ref<Process>` alive through the last CPU thread and any use of the
   executable spans. Stop code execution before removing an image.
   The loader sets direct CPU mode, takes only `CpuBase()` and refuses mappings that require
   rounding over a host page boundary. It never grants the guest temporary write access to code.
4. `registers` supplies the absolute PC and the top of the mapped main stack. This is normal
   process entry, not hbloader: leave X0 and LR zero. The SVC guest supplies a handle in X1 and TLS.
   Choose the platform from `title.process.platform`, not from a file name.

For library browsing, session code must send the frontend the selected title ID, display name,
version and original build IDs, main first. Use NUP metadata for localized names and icons.
NPDM's process name is a fallback. An NRO can carry a display name but no program ID. Keep
ID zero for that case and use a separate homebrew settings key. A path digest is not a title ID.

## Optional export redirect

`Options::redirect` names one public A64 function. For NRO the loader reads the MOD0
dynamic table. For plain NSOs it uses the header's `.dynstr` and `.dynsym` ranges,
relative to the decoded read-only segment. It checks the tables before mapping any text.
Only one defined, global, default-visible ELF64 function may match across all modules.
An undefined import does not count. The function must start on an instruction boundary,
fit in the original text and leave the initial process entry alone. Missing tables do not
trigger a scan for code patterns. An invalid table or ambiguous match leaves no redirect.

After `Options::patch`, the loader writes one non-linking branch into the provider's staged
text. The RX thunk image follows all modules, including BSS, on a host page boundary.
The entry must lie within the supplied thunk code and less than 128 MiB ahead of the
branch. An unreachable entry or a thunk that exceeds the combined budget returns `Error::Patch`.
No guest import, relocation, build ID or source byte changes.

## Limits

This subset accepts A64 36- or 39-bit synthetic META/ACI0 records with an empty signature
and key area before ACID (0x200 bytes on Switch, 0x300 on Switch 2). It does not grant
capabilities from NPDM. A32, extra process flags, execute-only NSO, compressed or extended
NRO, updates and add-ons are unsupported. Text, read-only data and writable data/BSS use
separate RX, R and RW mappings. NSO supports raw segments, LZ4 blocks and ZBIC frames.

Limits are 32 KiB for NPDM, 256 MiB per segment or extracted member, 512 MiB for selected
ExeFS files and 512 MiB for the combined mapped module layout. The stack has a separate
256 MiB limit. The loader seeds AOT from ELF64 function symbols, MOD0 dynamic entries and
the common data-relative `.eh_frame_hdr` table. Missing optional hints leave work to the JIT.
The guest startup code handles relocations.

## Verify

`ctest --preset linux -R libs/os/loader` runs synthetic programs. The nested fixture contains
a Zstandard member holding an NSO with a ZBIC data segment. Its 192 bytes are
`(i*i*i/11 + i*i/3) % 19` with integer division. The fixture used
[kinnay/zbic](https://github.com/kinnay/zbic/tree/11b08f2712264bbed731545085cbd9702096ceb7)
level 19 as an independent encoder. No code from that package is built or linked.

The optional Linux test executes the published
[Amberlith nightly](https://github.com/scarletnx/Amberlith/releases/tag/nightly-2026-12-16-21c75b5)
until `SetMemoryPermission`. It checks the file digest before running it. The host supplies a
simulated TLS page and handle, then exits on the first SVC. This does not boot services or
produce a suite report. Run from the repository root on a 4 KiB page host:

```sh
test_binary=$PWD/build/linux/libs/os/loader/test-libs-os-loader-loader
work=$(mktemp -d)
cd "$work"
curl -fLO https://github.com/scarletnx/Amberlith/releases/download/nightly-2026-12-16-21c75b5/amberlith-1.32.0-21c75b5.nro
"$test_binary" '[.homebrew]'
```

## Sources

- [Switchbrew NSO](https://switchbrew.org/wiki/NSO), [NRO](https://switchbrew.org/wiki/NRO)
  and [NPDM](https://switchbrew.org/wiki/NPDM) describe the wire layouts and permission flags.
- [Lichii ce9a6ca](https://github.com/zortos293/lichii/commit/ce9a6ca748bb841702f7b91dbaad85fc187c6cb6):
  `src/core/loader/{nro,nso}.cpp` and `src/core/file_sys/program_metadata.cpp`. Eden notices
  retained under GPL-3.0-or-later.
- [ScarletNX e1ceb81](https://github.com/scarletnx/ScarletNX/commit/e1ceb819bd2b48d11322bafc7852584c6c0a5c84):
  module order and entry discovery in `src/nx/loader/loader.c`, and the interpolative count
  decoder in `src/common/utilities/zbic.c`, adapted to C++ under GPL-3.0-or-later.
- `zbic.py` uses the [Zstandard 1.5.7](https://github.com/facebook/zstd/tree/v1.5.7)
  single-file generator under its BSD-3-Clause option. Only the generated private decoder
  changes magic and count dispatch. The normal library and its source tree stay unchanged.
  [LZ4 1.10.0](https://github.com/lz4/lz4/tree/v1.10.0/lib) uses BSD-2-Clause and
  [PicoSHA2 1.0.1](https://github.com/okdshin/PicoSHA2/tree/v1.0.1) uses MIT.
