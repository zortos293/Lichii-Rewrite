if(WIN32)
  set(source thread_windows.cpp)
else()
  set(source thread_posix.cpp)
endif()

lichii_library(SOURCES ${source} DEPS base)
lichii_test(thread SOURCES thread.test.cpp DEPS host/thread)
