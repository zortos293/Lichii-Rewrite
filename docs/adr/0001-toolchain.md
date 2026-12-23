# 1. Toolchain and layout

Date: 2026-12-23

## One compiler

Every target builds with upstream clang 23, pinned in `cmake/toolchain.json`. The Android NDK's own
clang lacks expansion statements, so Android uses our clang with the NDK's sysroot and libc++.

LLVM stopped publishing macOS archives after 23.1.5. macOS therefore uses 23.1.5 while every other
target uses 23.1.8.

On Linux, Windows and Android libc++ is linked statically, except in Qt programs, so a build does not
need the toolchain at run time. macOS uses the system's libc++ and the SDK's headers for it. A static
copy crashed there: dyld merges the weak symbols of both copies, and their versions differ.

## Two C++ libraries on Linux

The Qt project's Linux binaries use libstdc++, and a program that uses libc++ cannot link them. The
desktop app is therefore compiled with libstdc++ there. A folder marked `FRONTEND` is built twice on
Linux, once for each library. The emulator is another process and always uses libc++.

## Qt 6.12.1

Qt 6.10.1 does not compile as C++26 with libc++ 23: it uses `std::saturate_cast`, which has since been
renamed. Qt 6.11.1 fixed that.

## Optimisation

Presets build `RelWithDebInfo`, which means `-O2`. clang 23.1.8 crashes on some ScarletNX files at `-O3`,
which is what CMake's `Release` type would use.

## session and session/core

The plan's `libs/session` depends on `libs/os`. That would link the whole emulator into every
frontend, so the emulator's side of a session is a folder of its own, `libs/session/core`.

## Dependencies

CPM's source cache checks a hash once. After a refused download it finds the empty folder and accepts
it. We keep the downloaded archives instead, and CMake checks them at every configure.
