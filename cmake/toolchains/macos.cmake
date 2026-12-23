include("${CMAKE_CURRENT_LIST_DIR}/pins.cmake")
lichii_tool(llvm-macos _llvm)
string(JSON LICHII_CLANG_VERSION GET "${LICHII_PINS}" packages llvm-macos version)

set(CMAKE_C_COMPILER "${_llvm}/bin/clang")
set(CMAKE_CXX_COMPILER "${_llvm}/bin/clang++")
set(CMAKE_OSX_DEPLOYMENT_TARGET 14.4 CACHE STRING "Oldest macOS")

# The system's libc++ is older than the headers of this clang, so link the matching one.
set(CMAKE_CXX_STANDARD_LIBRARIES "-nostdlib++ ${_llvm}/lib/libc++.a ${_llvm}/lib/libc++abi.a")

lichii_tool(qt-host _qt)
list(APPEND CMAKE_PREFIX_PATH "${_qt}")
