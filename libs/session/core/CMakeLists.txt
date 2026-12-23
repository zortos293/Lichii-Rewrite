lichii_library(
  SOURCES session.cpp fake.cpp headless.cpp card.cpp guest.cpp
  DEPS base session settings cpu gpu host os os/fs/vfs os/service/fs os/loader os/svc
)

target_sources(lichii-session-core PRIVATE audio.cpp)
target_link_libraries(lichii-session-core PRIVATE lichii-host-audio lichii-os-service-audio)

lichii_test(card SOURCES card.test.cpp DEPS session/core)
lichii_test(guest SOURCES guest.test.cpp DEPS session/core)
