lichii_library(SOURCES volume.cpp romfs.cpp DEPS base os/kernel os/fs/container host/persistence)

if(BUILD_TESTING AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT CMAKE_CROSSCOMPILING)
  find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
  lichii_program(save-commit SOURCES recovery.cpp DEPS os/fs/vfs)
  add_test(NAME libs/os/fs/vfs/recovery
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/recovery.py" $<TARGET_FILE:save-commit>)
  set_tests_properties(libs/os/fs/vfs/recovery PROPERTIES TIMEOUT 60)
endif()
