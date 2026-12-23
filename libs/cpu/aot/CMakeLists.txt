lichii_dependency(picosha2)
lichii_dependency(zstd)

lichii_library(
  SOURCES builder.cpp cache.cpp
  DEPS base cpu/snx
)
target_link_libraries(lichii-cpu-aot PRIVATE picosha2 libzstd_static)

set(memory memory_posix.cpp)
if(WIN32)
  set(memory memory_windows.cpp)
endif()
lichii_test(cache SOURCES cache.test.cpp "${PROJECT_SOURCE_DIR}/tests/cpu/${memory}"
  DEPS cpu/aot cpu/testing)
