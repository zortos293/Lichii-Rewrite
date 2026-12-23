lichii_library(SOURCES runtime.cpp service.cpp wire.cpp DEPS base os/kernel)

lichii_test(wire SOURCES wire.test.cpp DEPS os/ipc)
lichii_test(ipc_message SOURCES ipc_message.test.cpp DEPS os)
lichii_fuzzer(wire SOURCES wire.fuzz.cpp DEPS os/ipc)
