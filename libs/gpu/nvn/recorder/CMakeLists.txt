lichii_library(
  SOURCES dispatch.cpp recorder.cpp
  DEPS base gpu/draw_state gpu/nvn/api gpu/nvn/objects
)
lichii_test(recorder SOURCES recorder.test.cpp DEPS gpu/nvn/recorder)
