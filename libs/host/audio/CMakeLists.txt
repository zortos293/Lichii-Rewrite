lichii_dependency(sdl3)
lichii_library(SOURCES output.cpp DEPS base host)
target_link_libraries(lichii-host-audio PRIVATE SDL3::SDL3-static)

lichii_test(queue SOURCES queue.test.cpp DEPS host/audio)
