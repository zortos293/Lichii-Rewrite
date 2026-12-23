find_program(glslang glslangValidator REQUIRED)
set(shader "${PROJECT_SOURCE_DIR}/libs/gpu/vk/overlay/composite.comp")
add_custom_command(OUTPUT composite.inc
  COMMAND "${glslang}" -V "${shader}" --vn kComposite -o composite.inc
  DEPENDS "${shader}" VERBATIM)

lichii_program(test-overlay-renderer SOURCES renderer.cpp composite.inc DEPS gpu/vk/overlay)
target_include_directories(test-overlay-renderer PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

add_subdirectory(frontend)
add_test(NAME tests/host/overlay/composite COMMAND xvfb-run -a
  $<TARGET_FILE:test-overlay-frontend> $<TARGET_FILE:test-overlay-renderer>)
set_tests_properties(tests/host/overlay/composite PROPERTIES
  TIMEOUT 60 ENVIRONMENT "VK_DRIVER_FILES=${LICHII_LAVAPIPE_ICD};QT_QPA_PLATFORM=xcb;QT_SCALE_FACTOR=1"
  FAIL_REGULAR_EXPRESSION "Validation Error;SYNC-HAZARD")
