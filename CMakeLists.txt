cmake_minimum_required(VERSION 3.28)
project(lichii VERSION 0.1.0 LANGUAGES C CXX)

if(NOT LICHII_CLANG_VERSION)
  message(FATAL_ERROR "Configure with a preset, for example: cmake --preset linux")
endif()
if(NOT CMAKE_CXX_COMPILER_VERSION VERSION_EQUAL LICHII_CLANG_VERSION)
  message(FATAL_ERROR "clang ${LICHII_CLANG_VERSION} is pinned, found ${CMAKE_CXX_COMPILER_VERSION}")
endif()

option(LICHII_DESKTOP "Build the QML desktop app" ON)
set(LICHII_SANITIZE "" CACHE STRING "Value for -fsanitize, for example address,undefined")

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)

if(LICHII_SANITIZE)
  add_compile_options(-fsanitize=${LICHII_SANITIZE} -fno-sanitize-recover=all -fno-omit-frame-pointer)
  add_link_options(-fsanitize=${LICHII_SANITIZE})
endif()

include(CTest)
include(cmake/dependencies.cmake)
include(cmake/lichii.cmake)

# Folders are found by their CMakeLists.txt, so a new unit never edits this file.
lichii_add_folders(libs)
lichii_add_folders(apps)
if(BUILD_TESTING)
  lichii_add_folders(tests)
endif()
