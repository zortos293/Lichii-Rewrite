lichii_library(
  SOURCES registry.cpp
  DEPS base cpu/aot
)

set(memory memory_posix.cpp)
if(WIN32)
  set(memory memory_windows.cpp)
endif()
lichii_test(registry SOURCES registry.test.cpp "${PROJECT_SOURCE_DIR}/tests/cpu/${memory}"
  DEPS cpu/images cpu/core cpu/testing)
