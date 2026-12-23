lichii_library(SOURCES fs.cpp DEPS base os/ipc os/service os/fs/vfs)
lichii_test(filesystem SOURCES fs.test.cpp amberlith.test.cpp DEPS os os/service/fs os/kernel/memory)
