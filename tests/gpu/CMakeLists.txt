lichii_dependency(SPIRV-Headers)
lichii_dependency(SPIRV-Tools)
target_compile_options(SPIRV-Tools-static PRIVATE -O0 -g0)
target_precompile_headers(SPIRV-Tools-static PRIVATE <vector> <string> <unordered_map> <unordered_set> <algorithm>)

lichii_test(renderer SOURCES renderer.test.cpp DEPS gpu)
lichii_test(shader SOURCES shader.test.cpp DEPS gpu/shader/snx LINK SPIRV-Tools-static)
lichii_test(shader_cases SOURCES shader_cases.test.cpp DEPS gpu/shader/snx LINK SPIRV-Tools-static)
lichii_test(shader_cache SOURCES shader_cache.test.cpp DEPS gpu/shader/snx LINK SPIRV-Tools-static)
