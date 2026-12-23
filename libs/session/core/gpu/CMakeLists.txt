lichii_library(
  SOURCES graphics.cpp
  DEPS base cpu gpu/memory gpu/nvn/api gpu/nvn/guest gpu/vk/renderer host/window os/loader os/svc os/service/vi os/kernel/memory
  LINK "$<LINK_ONLY:lichii-gpu-shader-snx>"
)
