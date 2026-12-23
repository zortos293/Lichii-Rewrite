lichii_library(SOURCES buffers.cpp DEPS base gpu/draw_state gpu/memory gpu/vk gpu/vk/device)

if(BUILD_TESTING AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_file(LICHII_LAVAPIPE_ICD NAMES lvp_icd.json "lvp_icd.${CMAKE_SYSTEM_PROCESSOR}.json"
    PATHS /usr/share/vulkan/icd.d REQUIRED)
  lichii_program(test-vk-buffers SOURCES buffers.test.cpp
    DEPS gpu/vk/buffer os/kernel/memory gpu/nvn/objects cpu/core cpu/testing LINK Catch2::Catch2WithMain xcb)
  add_test(NAME libs/gpu/vk/buffer/transfers
    COMMAND xvfb-run -a $<TARGET_FILE:test-vk-buffers>)
  set_tests_properties(libs/gpu/vk/buffer/transfers PROPERTIES
    ENVIRONMENT "VK_DRIVER_FILES=${LICHII_LAVAPIPE_ICD}"
    FAIL_REGULAR_EXPRESSION "Validation Error;SYNC-HAZARD" TIMEOUT 30)
endif()
