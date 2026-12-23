include("${CMAKE_CURRENT_LIST_DIR}/pins.cmake")
lichii_tool(llvm _llvm)
string(JSON LICHII_CLANG_VERSION GET "${LICHII_PINS}" packages llvm version)

set(CMAKE_C_COMPILER "${_llvm}/bin/clang")
set(CMAKE_CXX_COMPILER "${_llvm}/bin/clang++")
set(CMAKE_EXE_LINKER_FLAGS_INIT "-fuse-ld=lld")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "-fuse-ld=lld")

# libc++ is linked statically, so a build runs on a machine without this toolchain.
set(CMAKE_CXX_FLAGS_INIT "-stdlib=libc++")
set(CMAKE_CXX_STANDARD_LIBRARIES "-nostdlib++ -Wl,-Bstatic -lc++ -lc++abi -Wl,-Bdynamic")

lichii_tool(qt-host _qt)
list(APPEND CMAKE_PREFIX_PATH "${_qt}")
