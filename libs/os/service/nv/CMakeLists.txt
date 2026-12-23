lichii_library(SOURCES nvdrv.cpp DEPS base os/ipc os/service)
lichii_test(devices SOURCES nvdrv.test.cpp DEPS os os/service/nv os/kernel/memory)
