lichii_library(
  SOURCES pipeline.cpp state.cpp
  DEPS base gpu/draw_state gpu/shader gpu/vk/device gpu/vk/image)
lichii_test(state SOURCES state.test.cpp DEPS gpu/vk/pipeline)
