lichii_library(
  SOURCES session.cpp fake.cpp headless.cpp card.cpp
  DEPS base session settings cpu gpu host os os/fs/vfs os/service/fs
)

lichii_test(card SOURCES card.test.cpp DEPS session/core)
