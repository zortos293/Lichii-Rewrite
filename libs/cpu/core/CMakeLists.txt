lichii_library(
  SOURCES process.cpp
  DEPS base cpu/aot cpu/fault cpu/images cpu/snx
)

set(memory memory_posix.cpp)
set(page posix.test.cpp)
if(WIN32)
  set(memory memory_windows.cpp)
  set(page windows.test.cpp)
endif()
lichii_test(dispatch SOURCES dispatch.test.cpp "${PROJECT_SOURCE_DIR}/tests/cpu/${memory}"
  DEPS cpu/core cpu/testing)
lichii_test(fault_dispatch SOURCES fault.test.cpp "../fault/${page}"
  DEPS cpu/core cpu/fault cpu/testing)
