lichii_library(
  SOURCES storage.cpp texels.cpp texture.cpp
  DEPS gpu/image gpu/nvn/api gpu/nvn/replay
)

lichii_test(storage SOURCES storage.test.cpp DEPS gpu/nvn/texture)
