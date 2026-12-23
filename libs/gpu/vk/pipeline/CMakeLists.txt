lichii_dependency(SPIRV-Headers)
lichii_library(
  SOURCES pipeline.cpp state.cpp vertex.cpp control.cpp patch.cpp
  DEPS base gpu/draw_state gpu/shader gpu/vk/device gpu/vk/image
  LINK SPIRV-Headers::SPIRV-Headers)
lichii_test(state SOURCES state.test.cpp DEPS gpu/vk/pipeline)
