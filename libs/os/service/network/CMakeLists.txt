lichii_library(SOURCES ldn.cpp bsd.cpp DEPS base os/ipc os/service)
lichii_test(offline SOURCES offline.test.cpp DEPS os os/kernel/memory)
