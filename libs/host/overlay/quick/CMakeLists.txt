if(NOT LICHII_DESKTOP)
  return()
endif()

lichii_use_qt()
find_package(Qt6 6.12 REQUIRED COMPONENTS Quick)
lichii_library(SOURCES overlay.cpp DEPS host/overlay LINK Qt6::Quick)
