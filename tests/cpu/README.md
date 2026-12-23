# A64 conformance and kernel timings

Run `cmake --workflow --preset linux` from the repository root. To repeat just the CPU
programs after a build, run `ctest --preset linux -V -R '^tests/cpu/programs$'`.
The Linux jobs run the recompiler on x86-64 and ARM64. **A32 is unsupported.**

## Compare against QEMU

CI checks **recorded** results in `qemu.tsv`: symbol, Switch 1 reference, Switch 2
reference. Each result is the returned 64-bit word in hex or `undefined` for SIGILL.
QEMU has no Cortex-A78C model. The references use `cortex-a57` and `cortex-a78ae`
for the instructions tested here, not for console timing or system registers.

To run the **live** comparison on Linux, use `qemu-aarch64` 11.1.4 (Debian
`1:11.1.4+ds-1` for the recorded run). Pass `--qemu /path/to/qemu-aarch64` if it
is not on `PATH`:

```sh
cmake --workflow --preset linux
python3 tests/cpu/qemu.py build/linux/tests/cpu > build/linux/tests/cpu/live.tsv
diff -u tests/cpu/qemu.tsv build/linux/tests/cpu/live.tsv
```

The helper uses the addresses in `kernels.sym` to call each `k_` and `probe_`
function in a fresh `kernels.elf` process. The recompiler calls the same functions
from the flat image of that ELF. Review differences before changing the reference.
In particular:

- `probe_stlur` uses a base one byte past an aligned word and displacement −1.
  The result distinguishes a write at +511. `probe_ldapur` checks −256 and sign extension.
- Dot product, half precision arithmetic, FlagM, LSE and RCpc probes must fault on
  the A57 and return values on the A78C. Neither target supports SM4EKEY. Its
  undefined-instruction exception is a checked result, not evidence it runs.

## Read the results

`build/linux/tests/cpu/benchmarks.tsv` records one wall-clock sample per kernel
and guest model. Each starts in a fresh arena with a new thread. The timer covers
`Thread::Run`, including dispatch and any misses, but excludes setup and the
blocking AOT pass. Checksums gate CI. Timings do not: shared runners vary, and
these synthetic workloads do not measure game performance. The Linux job summary
and log include the unsanitized TSV, runner architecture, checkout SHA and litmus skips.

The `[litmus]` cases run the recompiler on the host. Only the Linux ARM64 runner
exercises the ARM64 emitter on real hardware. Neither QEMU nor the x86-64 results
validate weak ordering there. The exclusive monitor compares values: an intervening
A-B-A can let a store-exclusive succeed. That case reports the count as a skip,
not a pass. Four-thread trials also report a skip on smaller runners.
