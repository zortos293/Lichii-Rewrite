if(WIN32)
  configure_file(windows.hpp platform.inc COPYONLY)
  set(socket_library ws2_32)
else()
  configure_file(posix.hpp platform.inc COPYONLY)
endif()

lichii_library(SOURCES server.cpp DEPS base LINK ${socket_library})
target_include_directories(lichii-debug-loopback PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
