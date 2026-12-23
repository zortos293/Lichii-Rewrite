# One call per folder. The target name, and the names in DEPS, are the folder's path below libs/.

add_library(lichii-options INTERFACE)
target_compile_options(lichii-options INTERFACE
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wnon-virtual-dtor -Werror)
target_include_directories(lichii-options INTERFACE
  "${PROJECT_SOURCE_DIR}/libs" "${PROJECT_BINARY_DIR}/generated")

# The prebuilt Qt for Linux uses libstdc++, so code that links it cannot use libc++.
set(LICHII_QT_NEEDS_LIBSTDCXX OFF)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(LICHII_QT_NEEDS_LIBSTDCXX ON)
endif()

# Adds every direct subfolder of `folder` that has a CMakeLists.txt.
function(lichii_add_folders folder)
  cmake_path(ABSOLUTE_PATH folder BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" NORMALIZE)
  file(GLOB lists CONFIGURE_DEPENDS "${folder}/*/CMakeLists.txt")
  foreach(list IN LISTS lists)
    cmake_path(GET list PARENT_PATH directory)
    add_subdirectory("${directory}")
  endforeach()
endfunction()

function(_lichii_target_names out)
  set(names "")
  foreach(dep IN LISTS ARGN)
    string(REPLACE "/" "-" name "lichii-${dep}")
    list(APPEND names "${name}")
  endforeach()
  set(${out} "${names}" PARENT_SCOPE)
endfunction()

function(_lichii_library target sources deps links)
  if(sources)
    add_library(${target} STATIC ${sources})
    target_link_libraries(${target} PRIVATE lichii-options PUBLIC ${deps} ${links})
    target_include_directories(${target} PUBLIC
      "${PROJECT_SOURCE_DIR}/libs" "${PROJECT_BINARY_DIR}/generated")
  else()
    add_library(${target} INTERFACE)
    target_link_libraries(${target} INTERFACE ${deps} ${links})
    target_include_directories(${target} INTERFACE
      "${PROJECT_SOURCE_DIR}/libs" "${PROJECT_BINARY_DIR}/generated")
  endif()
endfunction()

# lichii_library([SOURCES a.cpp ...] [DEPS os/ipc ...] [LINK external::target ...] [FRONTEND])
#   A folder with headers only has no SOURCES.
#   FRONTEND: the desktop app links this folder, so all its DEPS must be FRONTEND too.
function(lichii_library)
  cmake_parse_arguments(PARSE_ARGV 0 arg "FRONTEND" "" "SOURCES;DEPS;LINK")
  if(arg_UNPARSED_ARGUMENTS)
    message(FATAL_ERROR "lichii_library: unknown arguments: ${arg_UNPARSED_ARGUMENTS}")
  endif()
  cmake_path(RELATIVE_PATH CMAKE_CURRENT_SOURCE_DIR BASE_DIRECTORY "${PROJECT_SOURCE_DIR}/libs"
    OUTPUT_VARIABLE module)
  _lichii_target_names(target "${module}")
  _lichii_target_names(deps ${arg_DEPS})
  _lichii_library(${target} "${arg_SOURCES}" "${deps}" "${arg_LINK}")

  if(arg_FRONTEND AND LICHII_DESKTOP AND LICHII_QT_NEEDS_LIBSTDCXX)
    list(TRANSFORM deps APPEND "-qt")
    _lichii_library(${target}-qt "${arg_SOURCES}" "${deps}" "${arg_LINK}")
    if(arg_SOURCES)
      set_target_properties(${target}-qt PROPERTIES EXCLUDE_FROM_ALL ON)
      target_compile_options(${target}-qt PRIVATE -stdlib=libstdc++)
    endif()
  endif()
endfunction()

# Call in a folder that links Qt, before its targets.
macro(lichii_use_qt)
  if(LICHII_QT_NEEDS_LIBSTDCXX)
    string(APPEND CMAKE_CXX_FLAGS " -stdlib=libstdc++")
    set(CMAKE_CXX_STANDARD_LIBRARIES "")
  endif()
endmacro()

# lichii_link(target [QT] folders...): QT picks the variants a Qt program can link.
function(lichii_link target)
  cmake_parse_arguments(PARSE_ARGV 1 arg "QT" "" "")
  _lichii_target_names(deps ${arg_UNPARSED_ARGUMENTS})
  if(arg_QT AND LICHII_QT_NEEDS_LIBSTDCXX)
    list(TRANSFORM deps APPEND "-qt")
  endif()
  target_link_libraries(${target} PRIVATE lichii-options ${deps})
endfunction()

# lichii_program(target [SOURCES ...] [DEPS ...] [LINK ...])
function(lichii_program target)
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "" "SOURCES;DEPS;LINK")
  add_executable(${target} ${arg_SOURCES})
  lichii_link(${target} ${arg_DEPS})
  target_link_libraries(${target} PRIVATE ${arg_LINK})
  if(MINGW)
    target_link_options(${target} PRIVATE -static)
  endif()
endfunction()

# lichii_test(name [SOURCES ...] [DEPS ...] [LINK ...]): a Catch2 program that CTest runs.
#   The CTest name is the folder's path plus `name`.
function(lichii_test name)
  if(NOT BUILD_TESTING)
    return()
  endif()
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "" "SOURCES;DEPS;LINK")
  lichii_dependency(catch2)
  cmake_path(RELATIVE_PATH CMAKE_CURRENT_SOURCE_DIR BASE_DIRECTORY "${PROJECT_SOURCE_DIR}"
    OUTPUT_VARIABLE folder)
  string(REPLACE "/" "-" target "test-${folder}-${name}")
  lichii_program(${target} SOURCES ${arg_SOURCES} DEPS ${arg_DEPS} LINK ${arg_LINK} Catch2::Catch2WithMain)
  if(CMAKE_SYSTEM_NAME STREQUAL "Android")
    return()
  endif()
  add_test(NAME "${folder}/${name}" COMMAND ${target})
endfunction()

# lichii_fuzzer(name [SOURCES ...] [DEPS ...]): a libFuzzer program, built by the linux-asan preset.
#   CTest runs it for a fixed number of inputs. Run it by hand for longer.
function(lichii_fuzzer name)
  if(NOT BUILD_TESTING OR NOT LICHII_SANITIZE MATCHES "fuzzer-no-link")
    return()
  endif()
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "" "SOURCES;DEPS")
  cmake_path(RELATIVE_PATH CMAKE_CURRENT_SOURCE_DIR BASE_DIRECTORY "${PROJECT_SOURCE_DIR}"
    OUTPUT_VARIABLE folder)
  string(REPLACE "/" "-" target "fuzz-${folder}-${name}")
  lichii_program(${target} SOURCES ${arg_SOURCES} DEPS ${arg_DEPS})
  target_link_options(${target} PRIVATE -fsanitize=fuzzer)
  add_test(NAME "${folder}/${name}-fuzz" COMMAND ${target} -runs=300000 -max_len=512 -seed=1)
endfunction()
