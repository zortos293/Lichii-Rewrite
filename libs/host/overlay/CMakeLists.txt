lichii_library(FRONTEND)
lichii_add_folders(.)

if(BUILD_TESTING AND LICHII_DESKTOP AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_subdirectory("${PROJECT_SOURCE_DIR}/tests/host/overlay" "${PROJECT_BINARY_DIR}/tests/host/overlay")
endif()
