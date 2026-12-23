if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  return()
endif()

find_program(glslang glslangValidator REQUIRED)
function(pipeline_shader source name)
  add_custom_command(OUTPUT "${name}.inc"
    COMMAND "${glslang}" -V "${CMAKE_CURRENT_SOURCE_DIR}/${source}" ${ARGN} --vn "${name}" -o "${name}.inc"
    DEPENDS "${source}" VERBATIM)
endfunction()
pipeline_shader(triangle.vert kVertex)
pipeline_shader(color.frag kRed)
pipeline_shader(color.frag kBlue -DBLUE)

lichii_program(test-vk-pipeline
  SOURCES draw.test.cpp kVertex.inc kRed.inc kBlue.inc
  DEPS gpu/vk/pipeline gpu/shader/snx
  LINK Catch2::Catch2WithMain xcb)
target_include_directories(test-vk-pipeline PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
add_test(NAME tests/pipeline/draw COMMAND xvfb-run -a $<TARGET_FILE:test-vk-pipeline>)
set_tests_properties(tests/pipeline/draw PROPERTIES
  ENVIRONMENT "VK_DRIVER_FILES=${LICHII_LAVAPIPE_ICD}"
  FAIL_REGULAR_EXPRESSION "Validation Error;SYNC-HAZARD;VUID-" TIMEOUT 60)
