# Upstream clang with the NDK's sysroot. The NDK's own clang 21 has no expansion statements.
include("${CMAKE_CURRENT_LIST_DIR}/pins.cmake")
lichii_tool(llvm _llvm)
lichii_tool(android-ndk _ndk)
string(JSON LICHII_CLANG_VERSION GET "${LICHII_PINS}" packages llvm version)

set(CMAKE_SYSTEM_NAME Android)
# Version 1 tells CMake that this file does all the work, instead of its own NDK support.
set(CMAKE_SYSTEM_VERSION 1)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(LICHII_ANDROID_API 29)

set(_prebuilt "${_ndk}/toolchains/llvm/prebuilt/linux-x86_64")
set(CMAKE_SYSROOT "${_prebuilt}/sysroot")
set(CMAKE_C_COMPILER "${_llvm}/bin/clang")
set(CMAKE_CXX_COMPILER "${_llvm}/bin/clang++")
set(CMAKE_C_COMPILER_TARGET aarch64-linux-android${LICHII_ANDROID_API})
set(CMAKE_CXX_COMPILER_TARGET ${CMAKE_C_COMPILER_TARGET})

set(CMAKE_CXX_FLAGS_INIT "-nostdinc++ -isystem ${CMAKE_SYSROOT}/usr/include/c++/v1")
# Google Play requires 16 KiB page support. The runtime libraries come from the NDK.
set(_runtime "${_prebuilt}/lib/clang/21/lib/linux")
set(_link "-fuse-ld=lld -Wl,-z,max-page-size=16384 -rtlib=compiler-rt -unwindlib=none")
string(APPEND _link " -nodefaultlibs")
set(CMAKE_EXE_LINKER_FLAGS_INIT "${_link}")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "${_link}")
set(_libraries "${_runtime}/libclang_rt.builtins-aarch64-android.a ${_runtime}/aarch64/libunwind.a -lc -ldl -lm")
set(CMAKE_C_STANDARD_LIBRARIES "${_libraries}")
set(CMAKE_CXX_STANDARD_LIBRARIES "-lc++_static -lc++abi ${_libraries}")

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE BOTH)
