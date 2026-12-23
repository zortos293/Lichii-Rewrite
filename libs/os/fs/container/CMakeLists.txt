lichii_dependency(picosha2)
lichii_dependency(zstd)

lichii_library(SOURCES bktr.cpp container.cpp ncz.cpp nup.cpp DEPS base os/fs)
target_link_libraries(lichii-os-fs-container PRIVATE libzstd_static picosha2)

lichii_test(container SOURCES container.test.cpp DEPS os/fs/container LINK picosha2 libzstd_static)
