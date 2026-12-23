lichii_library(SOURCES pl.cpp DEPS base os/ipc os/kernel/memory os/service)
set_source_files_properties(pl.cpp PROPERTIES COMPILE_OPTIONS "-Wno-c23-extensions")
