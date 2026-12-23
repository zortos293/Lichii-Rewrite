find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(nvngen "${PROJECT_SOURCE_DIR}/tools/nvngen")
set(spec "${scarletnx_SOURCE_DIR}/src/nx/gpu/nvn/nvn.hook")
set(bindings "${PROJECT_BINARY_DIR}/generated/gpu/nvn/api/bindings.hpp")
add_custom_command(OUTPUT "${bindings}"
  COMMAND Python3::Interpreter "${nvngen}/generate.py" "${spec}" "${bindings}"
  DEPENDS "${nvngen}/generate.py" "${spec}"
  VERBATIM)

lichii_library(SOURCES resolve.cpp "${bindings}" DEPS base gpu/nvn)
lichii_test(bindings SOURCES bindings.test.cpp DEPS gpu/nvn/api)

if(BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
  add_executable(nvn-reference "${scarletnx_SOURCE_DIR}/tools/hookgen/hookgen.c")
  add_test(NAME libs/gpu/nvn/api/parity
    COMMAND Python3::Interpreter "${nvngen}/parity.py" "$<TARGET_FILE:nvn-reference>"
      "${scarletnx_SOURCE_DIR}/src" "${bindings}")
endif()
