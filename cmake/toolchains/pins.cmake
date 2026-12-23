# Shared by every toolchain file: where tools/setup.py put the pinned tools.

set(CMAKE_TRY_COMPILE_PLATFORM_VARIABLES LICHII_TOOLCHAIN_DIR)

if(NOT LICHII_TOOLCHAIN_DIR)
  if(DEFINED ENV{LICHII_TOOLCHAIN_DIR})
    file(TO_CMAKE_PATH "$ENV{LICHII_TOOLCHAIN_DIR}" _lichii_dir)
  elseif(DEFINED ENV{HOME})
    set(_lichii_dir "$ENV{HOME}/.local/share/lichii-toolchain")
  else()
    file(TO_CMAKE_PATH "$ENV{USERPROFILE}/.local/share/lichii-toolchain" _lichii_dir)
  endif()
  set(LICHII_TOOLCHAIN_DIR "${_lichii_dir}" CACHE PATH "Where tools/setup.py installed the toolchain")
endif()

file(READ "${CMAKE_CURRENT_LIST_DIR}/../toolchain.json" LICHII_PINS)

function(lichii_tool package out_directory)
  string(JSON version GET "${LICHII_PINS}" packages ${package} version)
  set(directory "${LICHII_TOOLCHAIN_DIR}/${package}-${version}")
  if(NOT EXISTS "${directory}/.installed.json")
    message(FATAL_ERROR "${package} ${version} is not in ${LICHII_TOOLCHAIN_DIR}. Run tools/setup.sh.")
  endif()
  set(${out_directory} "${directory}" PARENT_SCOPE)
endfunction()

lichii_tool(ccache _lichii_ccache)
find_program(LICHII_CCACHE ccache HINTS "${_lichii_ccache}" "${_lichii_ccache}/bin" NO_DEFAULT_PATH REQUIRED)
set(CMAKE_C_COMPILER_LAUNCHER "${LICHII_CCACHE}")
set(CMAKE_CXX_COMPILER_LAUNCHER "${LICHII_CCACHE}")
