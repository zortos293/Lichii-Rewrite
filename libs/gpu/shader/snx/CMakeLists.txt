set(src "${scarletnx_SOURCE_DIR}/src")
set(shader "${src}/nx/gpu/shader")
set(sources shader decode spirv_translate spirv_compute structure shared_reach registers forms dataflow
  direct_eval emit_int emit_float emit_memory emit_texture emit_io emit_flow fuse vertex_fetch
  warp_idioms sm86_lone sm86_decode sm86_translate sm86_eval advanced_blend_spirv
  coverage_spirv capture_tiles_spirv depth_stencil_spirv write_log minmax_spirv sm53_sail)
list(TRANSFORM sources PREPEND "${shader}/")
list(TRANSFORM sources APPEND ".c")
add_library(snx-gpu STATIC ${sources} "${src}/common/utilities/spirv_emit.c")
set_target_properties(snx-gpu PROPERTIES C_STANDARD 23 C_EXTENSIONS ON)
target_compile_options(snx-gpu PRIVATE -O2)
target_include_directories(snx-gpu SYSTEM PUBLIC "${src}")

block()
  set(PROJECT_SOURCE_DIR "${scarletnx_SOURCE_DIR}")
  include("${scarletnx_SOURCE_DIR}/cmake/decodetree.cmake")
  include("${scarletnx_SOURCE_DIR}/cmake/sailgen.cmake")
  foreach(isa sm53 sm86)
    snx_decodetree(snx-gpu OUTPUT decode-${isa}.inc DECODE "${shader}/${isa}.decode"
      OPTIONS -w 16 --static-decode=decode_${isa})
    snx_sailgen_gpu(snx-gpu ${isa})
  endforeach()
endblock()

file(READ "${LICHII_CPMFILE}" pins)
string(JSON shader_revision GET "${pins}" scarletnx version)
configure_file(revision.hpp.in "${PROJECT_BINARY_DIR}/generated/gpu/shader/snx/revision.hpp" @ONLY)

lichii_library(SOURCES translate.cpp module.cpp cache.cpp DEPS base gpu/shader)
target_link_libraries(lichii-gpu-shader-snx PRIVATE snx-gpu)
