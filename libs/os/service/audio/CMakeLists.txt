lichii_library(SOURCES streams.cpp opus.cpp renderer.cpp DEPS base os/audio os/ipc os/kernel/memory os/service)
lichii_test(audio SOURCES audio.test.cpp renderer.test.cpp DEPS os os/service/audio os/kernel/memory)
