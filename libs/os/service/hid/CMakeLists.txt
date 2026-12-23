lichii_library(SOURCES hid.cpp DEPS base os/input os/ipc os/service os/kernel/memory)

lichii_test(hid SOURCES hid.test.cpp DEPS os os/kernel/memory)
