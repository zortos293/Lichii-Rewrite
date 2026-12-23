lichii_dependency(picosha2)
lichii_library(
  SOURCES session.cpp fake.cpp headless.cpp card.cpp guest.cpp journal.cpp romfs.cpp
  DEPS base session settings cpu gpu host os os/fs/vfs os/service/fs os/loader os/svc session/core/gpu
)
target_link_libraries(lichii-session-core PRIVATE picosha2)

if(WIN32)
  target_sources(lichii-session-core PRIVATE romfs_windows.cpp)
  target_link_libraries(lichii-session-core PRIVATE ntdll)
else()
  target_sources(lichii-session-core PRIVATE romfs_posix.cpp)
endif()

target_sources(lichii-session-core PRIVATE audio.cpp)
target_link_libraries(lichii-session-core PRIVATE lichii-host-audio lichii-os-service-audio)

target_sources(lichii-session-core PRIVATE input.cpp)
target_link_libraries(lichii-session-core PRIVATE lichii-host-input lichii-os-service-hid)

lichii_test(card SOURCES card.test.cpp journal.test.cpp DEPS session/core)
lichii_test(guest SOURCES guest.test.cpp DEPS session/core)
lichii_test(romfs SOURCES romfs.test.cpp DEPS session/core)
lichii_add_folders(.)
