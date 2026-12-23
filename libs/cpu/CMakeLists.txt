lichii_library(DEPS base)

lichii_add_folders(.)
target_link_libraries(lichii-cpu INTERFACE lichii-cpu-core)
