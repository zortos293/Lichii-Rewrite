lichii_dependency(opus)
lichii_library(SOURCES mixer.cpp opus.cpp renderer.cpp update.cpp DEPS base os/kernel/memory LINK opus)
