lichii_dependency(Vulkan-Headers)
lichii_dependency(volk)
target_link_libraries(volk PUBLIC Vulkan::Headers)
target_compile_definitions(volk PUBLIC VK_NO_PROTOTYPES)

find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(bans "${scarletnx_SOURCE_DIR}/src/common/gpu/vk/extension_bans.txt")
set(table "${PROJECT_BINARY_DIR}/generated/gpu/vk/device/quirks.inc")
add_custom_command(OUTPUT "${table}"
  COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/quirks.py" "${bans}" "${table}"
    "${CMAKE_SYSTEM_NAME}"
  DEPENDS quirks.py "${bans}"
  VERBATIM)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(surface surface.linux.cpp)
  set_source_files_properties(${surface} PROPERTIES COMPILE_DEFINITIONS
    "VK_USE_PLATFORM_XCB_KHR;VK_USE_PLATFORM_WAYLAND_KHR")
elseif(WIN32)
  set(surface surface.windows.cpp)
  set_source_files_properties(${surface} PROPERTIES COMPILE_DEFINITIONS VK_USE_PLATFORM_WIN32_KHR)
elseif(ANDROID)
  set(surface surface.android.cpp)
  set_source_files_properties(${surface} PROPERTIES COMPILE_DEFINITIONS VK_USE_PLATFORM_ANDROID_KHR)
else()
  set(surface surface.unsupported.cpp)
endif()

lichii_library(
  SOURCES capabilities.cpp device.cpp present.cpp quirks.cpp "${table}" ${surface}
  DEPS base gpu/vk gpu/shader host/window/native
  LINK volk::volk)
lichii_test(quirks SOURCES quirks.test.cpp DEPS gpu/vk/device)
lichii_test(device SOURCES device.test.cpp DEPS gpu/vk/device)

if(BUILD_TESTING AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_file(LICHII_LAVAPIPE_ICD NAMES lvp_icd.json "lvp_icd.${CMAKE_SYSTEM_PROCESSOR}.json"
    PATHS /usr/share/vulkan/icd.d REQUIRED)
  lichii_program(test-vk-present SOURCES present.test.cpp DEPS gpu/vk/device
    LINK Catch2::Catch2WithMain xcb)
  add_test(NAME libs/gpu/vk/device/present
    COMMAND xvfb-run -a -s "-noreset -screen 0 640x480x24" $<TARGET_FILE:test-vk-present>)
  set_tests_properties(libs/gpu/vk/device/present PROPERTIES
    ENVIRONMENT "VK_DRIVER_FILES=${LICHII_LAVAPIPE_ICD}"
    FAIL_REGULAR_EXPRESSION "Validation Error;SYNC-HAZARD" TIMEOUT 30)
  lichii_test(headless SOURCES headless.test.cpp DEPS gpu/vk/device)
  set_tests_properties(libs/gpu/vk/device/headless PROPERTIES
    ENVIRONMENT "VK_DRIVER_FILES=${LICHII_LAVAPIPE_ICD}"
    FAIL_REGULAR_EXPRESSION "Validation Error;SYNC-HAZARD" TIMEOUT 30)
endif()
