lichii_dependency(picosha2)
lichii_library(
  SOURCES session.cpp fake.cpp headless.cpp card.cpp guest.cpp journal.cpp
  DEPS base session settings cpu gpu host os os/fs/vfs os/service/fs os/loader os/svc session/core/gpu
)
target_link_libraries(lichii-session-core PRIVATE picosha2)

target_sources(lichii-session-core PRIVATE audio.cpp)
target_link_libraries(lichii-session-core PRIVATE lichii-host-audio lichii-os-service-audio)

lichii_test(card SOURCES card.test.cpp journal.test.cpp DEPS session/core)
lichii_test(guest SOURCES guest.test.cpp DEPS session/core)
lichii_add_folders(.)
