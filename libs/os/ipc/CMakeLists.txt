lichii_library(SOURCES service.cpp wire.cpp DEPS base os/kernel)

lichii_test(wire SOURCES wire.test.cpp DEPS os/ipc)
lichii_fuzzer(wire SOURCES wire.fuzz.cpp DEPS os/ipc)
