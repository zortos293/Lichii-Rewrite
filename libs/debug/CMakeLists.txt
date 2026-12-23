lichii_dependency(nlohmann_json)
lichii_dependency(miniz)

lichii_library(
  SOURCES diagnostics.cpp fixture.cpp bundle.cpp
  DEPS base session debug/loopback
)
target_link_libraries(lichii-debug PRIVATE miniz nlohmann_json::nlohmann_json)
lichii_test(diagnostics SOURCES diagnostics.test.cpp DEPS debug LINK miniz nlohmann_json::nlohmann_json)
lichii_add_folders(.)
