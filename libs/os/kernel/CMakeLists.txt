file(GLOB definitions CONFIGURE_DEPENDS RELATIVE "${PROJECT_SOURCE_DIR}/libs"
  "*.results" "../service/*/*.results")
lichii_osgen(results OUTPUTS results FILES ${definitions} SOURCES os/kernel/result_names.cpp)
lichii_library(
  SOURCES handle_table.cpp object.cpp result.cpp types.cpp ${results}
  DEPS base
)

lichii_add_folders(.)
