lichii_library(SOURCES vi.cpp producer.cpp DEPS base os/ipc os/service os/service/nv)
lichii_test(display SOURCES vi.test.cpp producer.test.cpp DEPS os os/service/vi os/kernel/memory)
