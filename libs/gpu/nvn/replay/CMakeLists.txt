lichii_library(
  SOURCES prepare.cpp replay.cpp
  DEPS base gpu gpu/draw_state gpu/image gpu/nvn/recorder
)
lichii_test(replay SOURCES replay.test.cpp DEPS gpu/nvn/replay)
