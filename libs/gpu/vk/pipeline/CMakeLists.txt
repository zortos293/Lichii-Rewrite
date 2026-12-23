lichii_dependency(SPIRV-Headers)
lichii_library(
  SOURCES pipeline.cpp state.cpp vertex.cpp fragment.cpp control.cpp patch.cpp spans.cpp span_interface.cpp
  DEPS base gpu/draw_state gpu/shader gpu/vk/device gpu/vk/image
  LINK SPIRV-Headers::SPIRV-Headers)
set_source_files_properties(spans.cpp PROPERTIES COMPILE_OPTIONS -Wno-c23-extensions)
lichii_test(state SOURCES state.test.cpp DEPS gpu/vk/pipeline)
