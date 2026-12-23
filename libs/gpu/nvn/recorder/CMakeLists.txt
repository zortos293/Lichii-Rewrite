lichii_library(
  SOURCES dispatch.cpp recorder.cpp state.cpp
  DEPS base gpu/draw_state gpu/nvn/api gpu/nvn/objects gpu/shader
)
lichii_test(recorder SOURCES recorder.test.cpp DEPS gpu/nvn/recorder)
