# Switch 1 Amberlith checks

`amberlith.py` is a host test driver for the C++ `lichii-run` process. It checks individual
`(suite, name)` results, not a pass percentage. It never substitutes the launcher's session JSON
for the guest's JSONL report.

```sh
ctest --preset linux -R '^tests/amberlith/' --output-on-failure
```

The comparator test uses **simulated** reports, including a pass and failure swapped between
cases. The launcher probe uses a synthetic file and the fake core. Neither test boots a guest.
Without `LICHII_AMBERLITH_NRO`, CTest reports both guest tests as skipped.

## Run a guest

The driver uses `--until-exit`, bounded SD import/export and plain IPC. Download the public NRO
outside the checkout:

```sh
asset=amberlith-1.32.0-21c75b5.nro
url=https://github.com/scarletnx/amberlith/releases/download/nightly-2026-12-16-21c75b5
curl -fL "$url/$asset" -o "/tmp/$asset"
echo "ffc37a1fc0d219eafcfe3fc857f356e3364307360f660b2c55ad01c314687b52  /tmp/$asset" | sha256sum -c
python3 tests/amberlith/amberlith.py run --group os --nro "/tmp/$asset" \
    --out build/linux/amberlith-os build/linux/apps/run/lichii-run
```

Use a new `--out` directory for each run. Omit it to discard the temporary run. The driver
verifies the NRO hash before launching, writes `sdmc/amberlith/mode` without `hooks`, waits up to
15 minutes for guest exit and requires a successful process and `core: real` session. It reads
only `sdmc/amberlith/runs/21c75b5/report.jsonl` from that run.

The CLI defaults to headless. Use `run --windowed` for NVN window cases. For example, on
Linux with Xvfb and Mesa lavapipe:

```sh
VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json \
  xvfb-run -a -s '-noreset -screen 0 1280x720x24' \
  python3 tests/amberlith/amberlith.py run --group nvn --windowed --nro "/tmp/$asset" \
    --out build/linux/amberlith-nvn build/linux/apps/run/lichii-run
```

This selects a [presentation window](../../apps/run/README.md#nvn-presentation) on the worker.
It does not change the mode, reference or comparison. On a Wayland desktop, set
`WAYLAND_DISPLAY=/nonexistent` and unset `WAYLAND_SOCKET` to force X11 for this example.

After a guest CPU fault inside a case, the CLI can relaunch this exact NRO with the same
in-memory card. Amberlith itself resumes from the journal and records the skipped case. As in
[the pinned runner](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/docs/Emulator.md#L30-L47),
there are at most 16 relaunches. All attempts share the driver's 15-minute deadline. A timed-out
run fails without retry. The driver rejects a mismatch between session `relaunches` and the
report's crash cases. It still compares every recorded crash to the reference, so a change
from `banned` to `crashed` is a difference, not a pass.

Use the default application applet, not `AppletType_None`. The unmodified NRO's
[`__appInit`](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/hooks.c#L98-L190)
initializes sm, checks the firmware version if needed and initializes the applet and HID before
it reads the mode file. Its own SD mount uses `fsp-srv`. The plain path unmounts it and opens
`time:u`, then `fsp-srv` again. The core must use the same counter epoch for CPU ticks and
`time:u`'s shared clock page. The host driver cannot supply or verify that epoch itself.

The `os` group requests `quick notime cpu fs kernel service`. The `nvn` group requests
`quick notime cpu nvn`. `all` combines them without asking for Amberlith's graphics family.
`cpu`, `kernel`, `fs` and `service` also work separately. Every run includes the judge and CPU.
To check an existing plain IPC report, run:

```sh
python3 tests/amberlith/amberlith.py compare --group os \
    build/linux/amberlith-os/sdmc/amberlith/runs/21c75b5/report.jsonl
```

An offline comparison cannot prove which process wrote a file. The run command checks that
separately. Exit 0 means no regression, 1 means case differences and 2 means the report or run
was invalid. A lost pass, changed tier, new failure, newly skipped case, changed skip reason,
missing or unknown case fails comparison. A known failure or skip becoming a pass is an
improvement. A crash is a skip with reason `crashed` in Amberlith and counts separately in the
summary. The driver rejects incomplete reports, duplicate cases, mismatched totals, different
builds and wrong modes, including hooks in a guest report.

For a CI job with a real core, fetch and check the NRO as above, pin lavapipe, and use:

```sh
cmake --preset linux -DLICHII_AMBERLITH_NRO="/tmp/$asset"
cmake --build --preset linux --target lichii-run
ctest --preset linux -R '^tests/amberlith/guest-' --output-on-failure
cmake --preset linux -U LICHII_AMBERLITH_NRO
```

## Reproduce the reference

`reference.tsv` records case names and outcomes from the public NRO, **not** Switch hardware
or a Lichii guest run. ScarletNX needs `hooks`: on the same NRO its plain IPC run stopped
opening `time:u` before it wrote a report. The hooks path tests different service entry points.
The NRO's [hooks documentation](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/docs/Hooks.md)
describes the differences. Its ScarletNX ban list also skips SM4EKEY and MRS DAIF. The Lichii
run does not identify itself as ScarletNX to inherit those skips.

Two runs on fresh cards took 451 and 446 seconds and produced identical TSV files. All 422
non-judge case names match the pinned [NRO catalogue](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/docs/cases.tsv).
The reference includes setup and self-checks: a pass at tier `none` does not validate an
expected answer.

| Family | Passed | Failed | Skipped | Passes at tier `none` |
|---|---:|---:|---:|---:|
| Judge | 863 | 0 | 1 | 851 |
| CPU | 36 | 0 | 2 | 0 |
| Kernel | 30 | 0 | 0 | 2 |
| FS | 15 | 0 | 0 | 2 |
| Service | 122 | 0 | 3 | 14 |
| Looked-up NVN | 98 | 4 | 0 | 5 |
| Maxwell (unsupported) | 100 | 6 | 6 | 4 |

The four NVN failures are OpenGL sync conversion, depth bounds and two conservative raster
cases. Service skips cover temporary storage on a fresh launch, `ngct:u` and time permissions.
The judge skipped a multi-core frame check. No case crashed.

Use Ubuntu 24.04 x86-64, Mesa 25.2.8 lavapipe (LLVM 20.1.2), `patchelf` and the NRO above.
Set `checkout` to the absolute path of this checkout and run in a scratch directory outside it.
Use the AppImage's loader and libraries for the runtime and system libraries for lavapipe.
The reference program copies its executable
on recompile, so use the actual executable rather than the AppImage launcher.

```sh
git clone --depth 1 -b main-c205775 https://github.com/scarletnx/ScarletNX.git
curl -fLO https://github.com/scarletnx/ScarletNX/releases/download/main-c205775/ScarletNX-linux-x86_64.AppImage
echo "09e1a34078eb7fcc0f28f328afe04c434ce60e1035bb965e5006aea0be5bd94d  ScarletNX-linux-x86_64.AppImage" | sha256sum -c
chmod +x ScarletNX-linux-x86_64.AppImage
./ScarletNX-linux-x86_64.AppImage --appimage-extract
cp AppDir/shared/bin/scarletnx ./scarletnx
patchelf --set-interpreter "$PWD/AppDir/lib/ld-linux-x86-64.so.2" \
    --force-rpath --set-rpath "$PWD/AppDir/lib:/usr/lib/x86_64-linux-gnu" ./scarletnx
LD_LIBRARY_PATH=/usr/lib/x86_64-linux-gnu VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json \
    /usr/bin/python3 ScarletNX/scripts/amberlith.py run --runtime ./scarletnx \
    --nro "/tmp/$asset" --mode 'quick notime cpu kernel fs service nvn hooks' \
    --out reference --jobs 3 --timeout 360
python3 "$checkout/tests/amberlith/amberlith.py" record reference/report.jsonl > measured.tsv
diff -u "$checkout/tests/amberlith/reference.tsv" measured.tsv
```

Review every changed row before updating the baseline. Do not commit the NRO, executables,
raw reports, logs or captures.

The route split follows [`RunNvn`](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_nvn.c#L4059-L4070).
Direct deko3d and own-layer cases run before the first looked-up NVN resolution. Recording tags
them `maxwell`. Comparison uses the recorded identities, not order or a substring search. Their
results and omissions are reported but do not affect the NVN gate. The unmodified NRO still
attempts these cases, so a crash that prevents the final summary fails the run.

Case names: Copyright 2026 Amberlith contributors,
[GPL-3.0-or-later](https://github.com/scarletnx/amberlith/tree/21c75b5ff574a4b7c596721ba36cef27c5da12e2).
Reference runtime and recording harness: Copyright 2026 the ScarletNX contributors,
[GPL-3.0-or-later](https://github.com/scarletnx/ScarletNX/tree/c2057750a376efca3f983cdadb2c5ad6b060ab1f).
