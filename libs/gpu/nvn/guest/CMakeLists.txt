lichii_library(
  SOURCES bind.cpp descriptors.cpp guest.cpp program.cpp resources.cpp sampler.cpp state.cpp window.cpp
  DEPS base gpu/nvn/api gpu/nvn/replay gpu/nvn/texture gpu/shader
)
