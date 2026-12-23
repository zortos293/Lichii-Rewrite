lichii_dependency(scarletnx)

lichii_library(
  SOURCES
    aot.c
    bridge.c
    layout.cpp
  DEPS base
)

# Private, so nothing else sees ScarletNX's headers.
target_link_libraries(lichii-cpu-snx PRIVATE scarletnx-recompiler)
target_include_directories(lichii-cpu-snx SYSTEM PRIVATE
  $<TARGET_PROPERTY:snx_recompiler_base,INTERFACE_INCLUDE_DIRECTORIES>)
# ScarletNX's headers are GNU C23.
set_target_properties(lichii-cpu-snx PROPERTIES C_STANDARD 23 C_EXTENSIONS ON)
if(MINGW)
  # Jump straight back to the C dispatch loop. SEH cannot unwind every generated poll stub under Wine.
  target_compile_definitions(lichii-cpu-snx PRIVATE __USE_MINGW_SETJMP_NON_SEH)
endif()
