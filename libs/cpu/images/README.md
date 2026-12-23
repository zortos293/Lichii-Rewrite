# Mapping executable images

`images::Attach` wraps the validated CPU process. Pass its `Generation` and `Publish`
callbacks and the same `ProcessConfig` used to create it. The wrapper owns the
process. It keeps no startup image spans. Startup compilation stays in the core.

The loader uses the normal `Process` interface:

1. Map the guest memory and apply approved edits. Pass `Map` the final executable
   span and **absolute guest addresses** of function starts. Finish writing before
   `Map` and keep the bytes readable through `Unmap`. The entry list only needs to
   live through `Map`.
2. Run after `Map` succeeds. For a later host edit, quiesce writers and execution
   as needed and call `Invalidate` on the edited range.
3. Stop execution of the image, including suspended calls into it. Call `Unmap`
   with the base of a successful dynamic mapping before releasing its memory.
   The core retires dispatch entries first. The wrapper then joins that mapping's
   worker outside the locks. An in-flight native compile can delay removal.

Seeded A64 spans up to 1 GiB use `aot::Start` with one image. The private title
cache stores each NRO under `nro/<lowercase SHA-256 of the final executable span>`.
The digest selects an archive, not executable code. The AOT store also checks the
guest layout, entries, CPU features and compiler identity. A different layout can
replace the archive for the same bytes. The store's size limits apply per archive.
An empty cache path disables persistence.

On a miss the JIT remains available while the worker compiles its snapshot.
Publication uses the generation from before the snapshot. If the core refuses it,
the worker discards the module. A later map can try again. A warm hit publishes
before `Map` returns.

Run `ctest --preset linux -R libs/cpu/images` for synthetic A64 tests. These feed
the CPU the loader's output directly, without parsing an NRO or mapping OS pages.
