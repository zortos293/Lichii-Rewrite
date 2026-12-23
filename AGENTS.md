# AGENTS

Lichii is a Switch and Switch 2 emulator in C++26. This repository is public: never commit game
data, keys, firmware, captures or anything from a leaked SDK, and keep them out of pull requests,
CI logs and artifacts.

## Build and test

On Ubuntu 24.04:

```sh
tools/setup.sh                              # once, and after cmake/toolchain.json changes
cmake --workflow --preset linux             # configure, build, test
cmake --workflow --preset linux-asan        # the same with ASan, UBSan and fuzzers
cmake --workflow --preset windows-cross     # Windows build, tests under Wine
```

| Preset | Host | Setup |
|---|---|---|
| linux, linux-asan | Linux x86-64 or arm64 | `tools/setup.sh linux` |
| windows-cross | Linux x86-64 | `tools/setup.sh windows-cross` |
| windows | Windows x86-64 with Python, CMake and Ninja | `python tools/setup.py windows` |
| android | Linux x86-64 | `tools/setup.sh android` |
| macos | macOS arm64 with Xcode, CMake and Ninja | `python3 tools/setup.py macos` |

- Presets are the only supported way to build. Output goes to `build/<preset>/`.
- After the first run: `cmake --build --preset linux && ctest --preset linux -R libs/os`.
- A test's name is its path, for example `libs/base/base`.
- Before you push: `tools/format.sh` and `python3 tools/lint/lint.py`.
- The toolchain lives in `~/.local/share/lichii-toolchain`. Set `LICHII_TOOLCHAIN_DIR` to move it.

## Pins

- `cmake/toolchain.json` pins every compiler, SDK and Qt archive by SHA-256. The compiler version is
  nowhere else.
- `cpmfile.json` pins third-party source by SHA-512. Call `lichii_dependency(name)` in the folder that
  needs it. An entry without a hash stops the configure step.
- After a compiler bump, `tests/cxx26` fails for every C++26 feature that changed. Check each one,
  then rerun `tests/cxx26/run.py` with `--update`.
- Use a C++26 feature only if `tests/cxx26/expected.csv` says yes for `linux` and `windows`. Code that
  the desktop app links also needs `linux-qt`.

## Layers

`tools/lint/layers.json` lists what each folder may include, and CI enforces it.

- `libs/os` never includes Vulkan, Qt or SDL. `libs/gpu/vk` never includes NVN types.
- Only `libs/cpu/snx` and `libs/gpu/shader/snx` include ScarletNX headers.
- Only `libs/gpu/vk` includes Vulkan, only `libs/host` SDL, and only `apps/desktop` Qt.
- The frontends use `libs/session` and `libs/session/transport`. Only `libs/session/core` and
  `apps/run` see the emulator.
- Include a header by its path below `libs/`: `#include "os/ipc/wire.hpp"`.
- A third-party header must match an entry under `externals`.

## Code

- No macros, except include guards in C headers and `base/assert.hpp`.
- Platform checks (`#ifdef _WIN32`) only in `libs/host`. Elsewhere, write one source file per system and
  pick it in CMake.
- An unimplemented guest call reports itself with `lichii::Unimplemented("nn::...")`, which names and
  counts it. It never pretends to have worked. Comments like TODO are rejected.
- Title IDs only in `data/profiles`. Driver exceptions only in the quirk table.
- Comments hold hardware facts and sources, two lines at most. Reasons for a design go in `docs/adr`.
- Read the environment only in `libs/base/environment.cpp`. Everything else is a setting.
- Ported code keeps its original copyright lines, and the pull request links the source commit.
- C++ names: `PascalCase` types and functions, `snake_case` variables and fields, `kPascalCase`
  constants, `g_` for globals. Everything is in namespace `lichii`.

## Adding a unit

One folder, one CMake target, one owner at a time. Many threads work in parallel, so stay in yours.

1. Create the folder with a `CMakeLists.txt`. Its parent finds it, so no other file changes. Most folders
   from the plan already exist.
2. Declare it. `DEPS` are paths below `libs/`:

   ```cmake
   lichii_library(
     SOURCES wire.cpp
     DEPS base os/kernel
   )
   lichii_test(wire SOURCES wire.test.cpp DEPS os/ipc)
   ```

   `lichii_fuzzer(name SOURCES name.fuzz.cpp DEPS ...)` adds a libFuzzer program that `linux-asan` runs.
   If it has subfolders, end with `lichii_add_folders(.)`.
3. Tests sit beside the code as `*.test.cpp` and use Catch2. Tests that span units go in `tests/`.

`lichii_library(FRONTEND ...)` marks a folder that the desktop app links.

## Pull requests

- Shared contract headers are listed under `contracts` in `tools/lint/layers.json`. Changing one needs
  its own pull request, titled `Contract: ...`. Adding one does not.
- The jobs in `ci.yml` must pass. The jobs in `report.yml` only report; say so if you broke one.
- Say what you ran and what you did not. Wine is not Windows, and a software GPU is not a GPU.
