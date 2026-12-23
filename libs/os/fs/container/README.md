# Plain container readers

Link `os/fs/container` and use `lichii::os::fs::container`. Pass immutable, already-readable
bytes, not a path. The input must stay alive and unchanged while any returned view is in use.
`Slice` checks an offset and length without adding them first. An empty slice at EOF succeeds;
a short read is an error.

| Entry point | Result and limits |
|---|---|
| `OpenNsp` | PFS0 files in table order. No overlapping bodies or duplicate names. |
| `OpenXci` | Unsigned `HEAD`, root HFS0 and one HFS0 per partition. Checks the root header digest and each declared hash region. |
| `OpenNca` | Unsigned NCA3 with plain version 2 filesystem headers and no hash layers. Checks the section-header digests. Returns the original slots, filesystem kinds and section byte ranges. |
| `NczSize`, `DecodeNcz` | The size probe checks the NCA header and the contiguous plain section table. Decode accepts one Zstandard frame or v2 NCZBLOCK, including short and stored blocks. The returned NCA borrows the output buffer. |
| `OpenNup` in `nup.hpp` | NUP v1 packages, standard metadata TLVs, directories and members. Checks the TOC digest before walking the tree. Preserves unknown tags. |
| `OpenBktr` in `bktr.hpp` | A standalone BKTR v1 indirect map. Supply the 16-byte header, the table (one 16 KiB root followed by its leaves), and separate plain base and patch spans. `Read` can cross any number of mappings. A second level of index nodes is unsupported. |

Opening a directory does not open the files in it. For example, pass an archive member's `data`
to `OpenNca` separately. A successful outer parse says nothing about that member's protection.
`ProtectedOrOpaque` means the reader cannot establish the required plain layout. The readers
do not authenticate signatures, process protected content or mount filesystems. Digests check
consistency, not authenticity.

## Reading NUP

`Package::root`, `exefs` and `romfs` index `Nup::directories`. Each directory lists the indices
of its subdirectories and files separately. `Member::stored` contains the original extent.
`Member::Extract` copies raw bytes or decompresses a single Zstandard frame, then checks the file
digest. An empty file takes an empty output span. The reader limits the TOC to 64 MiB, the tree
to one million nodes, metadata to 65,536 tags and each compressed member to 256 MiB decoded.
It does not select updates, merge directories or interpret the contents of metadata values.

`Extract` and `DecodeNcz` require separate, exact-size caller buffers. Check the requested size
against your own memory budget before allocating. Discard the output on error. Neither operation
spills to disk or caches decoded data. For partial reads, use `Slice` on the resulting bytes.

## Verification and sources

`ctest --preset linux -R libs/os/fs/container` runs the in-memory fixtures. They construct the
wire records independently of the readers. No files from a console are required.

Layout and behavior references at Lichii commit
[9f36998388ae](https://github.com/zortos293/lichii/commit/9f36998388aecb8340261bbb98b509fc68fd9cc4):

- [Package writer](https://github.com/zortos293/lichii/blob/9f36998388aecb8340261bbb98b509fc68fd9cc4/src/core/file_sys/nup_writer.cpp)
  and [reader](https://github.com/zortos293/lichii/blob/9f36998388aecb8340261bbb98b509fc68fd9cc4/src/core/file_sys/nup_container.cpp).
- [Partition records](https://github.com/zortos293/lichii/blob/9f36998388aecb8340261bbb98b509fc68fd9cc4/src/core/file_sys/partition_filesystem.h)
  and [card header](https://github.com/zortos293/lichii/blob/9f36998388aecb8340261bbb98b509fc68fd9cc4/src/core/file_sys/card_image.h).
- [Archive and bucket-tree structures](https://github.com/zortos293/lichii/tree/9f36998388aecb8340261bbb98b509fc68fd9cc4/src/core/file_sys/fssystem)
  and [plain NCZ fixtures](https://github.com/zortos293/lichii/blob/9f36998388aecb8340261bbb98b509fc68fd9cc4/src/tests/core/ncz_decompressor.cpp).

The source files retain the Eden and Lichii notices. The reference includes GPL-2.0-or-later
and GPL-3.0-or-later work. The reader uses [PicoSHA2 1.0.1](https://github.com/okdshin/PicoSHA2/tree/v1.0.1)
(MIT) and [Zstandard 1.5.7](https://github.com/facebook/zstd/tree/v1.5.7) (BSD-3-Clause option).
