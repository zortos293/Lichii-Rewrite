if(WIN32)
  set(platform windows.cpp)
elseif(APPLE)
  set(platform posix.cpp apple.cpp)
else()
  set(platform posix.cpp linux.cpp)
endif()

lichii_library(FRONTEND
  SOURCES launcher.cpp local.cpp pipe.cpp ${platform}
  DEPS base session
)
