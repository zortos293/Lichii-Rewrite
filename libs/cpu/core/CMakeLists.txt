lichii_library(
  SOURCES process.cpp
  DEPS base cpu/snx
)

set(memory memory_posix.cpp)
if(WIN32)
  set(memory memory_windows.cpp)
endif()
lichii_test(dispatch SOURCES dispatch.test.cpp "${PROJECT_SOURCE_DIR}/tests/cpu/${memory}"
  DEPS cpu/core cpu/testing)
