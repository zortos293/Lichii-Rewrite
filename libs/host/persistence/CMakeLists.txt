if(WIN32)
  set(platform snapshot_windows.cpp)
else()
  set(platform snapshot_posix.cpp)
endif()

lichii_library(SOURCES snapshot.cpp ${platform} DEPS base)
