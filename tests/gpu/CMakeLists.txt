lichii_dependency(SPIRV-Headers)
lichii_dependency(SPIRV-Tools)
target_compile_options(SPIRV-Tools-static PRIVATE -O0 -g0)
target_precompile_headers(SPIRV-Tools-static PRIVATE <vector> <string> <unordered_map> <unordered_set> <algorithm>)

lichii_test(renderer SOURCES renderer.test.cpp DEPS gpu)
lichii_test(shader SOURCES shader.test.cpp DEPS gpu/shader/snx LINK SPIRV-Tools-static)
lichii_test(shader_cases SOURCES shader_cases.test.cpp DEPS gpu/shader/snx LINK SPIRV-Tools-static)
lichii_test(shader_cache SOURCES shader_cache.test.cpp DEPS gpu/shader/snx LINK SPIRV-Tools-static)
if(BUILD_TESTING AND NOT CMAKE_SYSTEM_NAME STREQUAL "Android")
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_test(NAME tests/gpu/shader_restart COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/shader_restart.py" ${CMAKE_CROSSCOMPILING_EMULATOR}
    "$<TARGET_FILE:test-tests-gpu-shader_cache>")
endif()
