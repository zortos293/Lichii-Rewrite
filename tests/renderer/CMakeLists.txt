if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_file(LICHII_LAVAPIPE_ICD NAMES lvp_icd.json "lvp_icd.${CMAKE_SYSTEM_PROCESSOR}.json"
    PATHS /usr/share/vulkan/icd.d REQUIRED)
  lichii_program(test-vk-renderer SOURCES replay.test.cpp
    DEPS gpu/vk/renderer gpu/nvn/replay gpu/shader/snx os/kernel/memory LINK Catch2::Catch2WithMain xcb)
  add_test(NAME tests/renderer/replay
    COMMAND xvfb-run -a -s "-noreset -screen 0 640x480x24" $<TARGET_FILE:test-vk-renderer>)
  set_tests_properties(tests/renderer/replay PROPERTIES
    ENVIRONMENT "VK_DRIVER_FILES=${LICHII_LAVAPIPE_ICD}"
    FAIL_REGULAR_EXPRESSION "Validation Error;SYNC-HAZARD" TIMEOUT 30)
endif()
