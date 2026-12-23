lichii_library(SOURCES acc.cpp DEPS base os/ipc os/service)
set_source_files_properties(acc.cpp PROPERTIES COMPILE_OPTIONS "-Wno-c23-extensions")
