lichii_library(
  SOURCES renderer.cpp target.cpp draw.cpp feedback.cpp indirect.cpp vertex.cpp descriptors.cpp queries.cpp
  DEPS base gpu gpu/draw_state gpu/memory gpu/shader gpu/vk/buffer gpu/vk/device gpu/vk/image gpu/vk/pipeline)
