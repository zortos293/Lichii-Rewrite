# llvm-mingw, for a Windows host and for cross builds from Linux.
include("${CMAKE_CURRENT_LIST_DIR}/pins.cmake")
lichii_tool(llvm-mingw LICHII_MINGW)
string(JSON LICHII_CLANG_VERSION GET "${LICHII_PINS}" packages llvm version)

set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)

set(_suffix "")
if(CMAKE_HOST_WIN32)
  set(_suffix ".exe")
endif()
set(_prefix "${LICHII_MINGW}/bin/x86_64-w64-mingw32-")
set(CMAKE_C_COMPILER "${_prefix}clang${_suffix}")
set(CMAKE_CXX_COMPILER "${_prefix}clang++${_suffix}")
set(CMAKE_RC_COMPILER "${_prefix}windres${_suffix}")

lichii_tool(qt-windows LICHII_QT_WINDOWS)
list(APPEND CMAKE_PREFIX_PATH "${LICHII_QT_WINDOWS}")

# Qt's tools and DLLs need the C++ runtime of this compiler beside them.
foreach(_dll libc++.dll libunwind.dll)
  file(COPY_FILE "${LICHII_MINGW}/x86_64-w64-mingw32/bin/${_dll}" "${LICHII_QT_WINDOWS}/bin/${_dll}"
    ONLY_IF_DIFFERENT)
endforeach()

if(NOT CMAKE_HOST_WIN32)
  lichii_tool(qt-host _qt_host)
  set(QT_HOST_PATH "${_qt_host}")
  set(QT_HOST_PATH_CMAKE_DIR "${_qt_host}/lib/cmake")
  set(CMAKE_CROSSCOMPILING_EMULATOR "${CMAKE_CURRENT_LIST_DIR}/../../tools/wine.sh")
  set(CMAKE_FIND_ROOT_PATH "${LICHII_MINGW}/x86_64-w64-mingw32" "${LICHII_QT_WINDOWS}")
  set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
  set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
  set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
  set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE BOTH)
endif()
