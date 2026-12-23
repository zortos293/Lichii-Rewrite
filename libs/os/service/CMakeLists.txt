file(GLOB definitions CONFIGURE_DEPENDS RELATIVE "${PROJECT_SOURCE_DIR}/libs" "*.swipc" "*/*.swipc")
list(TRANSFORM definitions APPEND ".cpp" OUTPUT_VARIABLE sources)
lichii_osgen(ipc OUTPUTS ipc FILES ${definitions} SOURCES os/service/declared.cpp ${sources})
lichii_library(SOURCES family.cpp ${ipc} DEPS base os/ipc)

lichii_add_folders(.)
