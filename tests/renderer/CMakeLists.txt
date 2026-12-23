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

  find_program(glslang glslangValidator REQUIRED)
  function(stream_shader stage name)
    add_custom_command(OUTPUT "stream.${stage}.inc"
      COMMAND "${glslang}" -V "${CMAKE_CURRENT_SOURCE_DIR}/stream.${stage}"
        --vn "${name}" -o "stream.${stage}.inc"
      DEPENDS "stream.${stage}" VERBATIM)
  endfunction()
  stream_shader(vert kVertex)
  stream_shader(frag kFragment)
  stream_shader(flat.frag kFlat)
  stream_shader(tese kEvaluation)
  stream_shader(point.tese kPointEvaluation)
  stream_shader(patch.vert kPatchVertex)
  lichii_test(vertex SOURCES vertex.test.cpp stream.vert.inc stream.frag.inc stream.tese.inc
    stream.patch.vert.inc stream.point.tese.inc stream.flat.frag.inc
    DEPS gpu/vk/renderer gpu/vk/pipeline os/kernel/memory LINK SPIRV-Tools-static)
  target_include_directories(test-tests-renderer-vertex PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
  set_tests_properties(tests/renderer/vertex PROPERTIES
    ENVIRONMENT "VK_DRIVER_FILES=${LICHII_LAVAPIPE_ICD}"
    FAIL_REGULAR_EXPRESSION "Validation Error;SYNC-HAZARD;VUID-" TIMEOUT 30)
endif()
