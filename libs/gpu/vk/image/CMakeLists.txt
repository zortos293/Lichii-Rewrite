lichii_library(
  SOURCES format.cpp transfer.cpp
  DEPS base gpu/draw_state gpu/image gpu/vk gpu/vk/device
)

lichii_test(transfer SOURCES transfer.test.cpp DEPS gpu/vk/image)
