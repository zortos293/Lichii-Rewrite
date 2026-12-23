if(WIN32)
  set(entry windows.cpp)
else()
  set(entry posix.cpp)
endif()

lichii_program(lichii-run
  SOURCES main.cpp server.cpp ${entry}
  DEPS base session/core session/transport
)

if(MINGW)
  target_link_options(lichii-run PRIVATE -municode)
endif()

if(BUILD_TESTING AND NOT CMAKE_SYSTEM_NAME STREQUAL "Android")
  add_test(NAME apps/run/version COMMAND lichii-run --version)
  set_tests_properties(apps/run/version PROPERTIES PASS_REGULAR_EXPRESSION "lichii-run ${PROJECT_VERSION}")
endif()
