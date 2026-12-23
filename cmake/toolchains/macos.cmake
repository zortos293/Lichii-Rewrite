include("${CMAKE_CURRENT_LIST_DIR}/pins.cmake")
lichii_tool(llvm-macos _llvm)
string(JSON LICHII_CLANG_VERSION GET "${LICHII_PINS}" packages llvm-macos version)

set(CMAKE_C_COMPILER "${_llvm}/bin/clang")
set(CMAKE_CXX_COMPILER "${_llvm}/bin/clang++")
set(CMAKE_OSX_DEPLOYMENT_TARGET 14.4 CACHE STRING "Oldest macOS")

# The system's libc++ is in every process, and dyld merges its weak symbols with those of a second copy.
# So we build with the SDK's headers and link the system's library.
execute_process(COMMAND xcrun --sdk macosx --show-sdk-path OUTPUT_VARIABLE _sdk
  OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
set(CMAKE_OSX_SYSROOT "${_sdk}")
set(CMAKE_CXX_FLAGS_INIT "-nostdinc++ -isystem ${_sdk}/usr/include/c++/v1")

lichii_tool(qt-host _qt)
list(APPEND CMAKE_PREFIX_PATH "${_qt}")
