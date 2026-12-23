configure_file(version.hpp.in "${PROJECT_BINARY_DIR}/generated/base/version.hpp" @ONLY)

lichii_library(FRONTEND
  SOURCES
    assert.cpp
    log.cpp
    unimplemented.cpp
)

lichii_test(base
  SOURCES
    log.test.cpp
    unimplemented.test.cpp
  DEPS base
)
