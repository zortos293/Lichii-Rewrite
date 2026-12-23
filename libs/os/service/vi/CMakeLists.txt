lichii_library(SOURCES vi.cpp DEPS base os/ipc os/service)
lichii_test(display SOURCES vi.test.cpp DEPS os os/service/vi os/kernel/memory)
