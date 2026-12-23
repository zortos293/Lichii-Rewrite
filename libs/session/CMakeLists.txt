lichii_library(FRONTEND
  SOURCES message.cpp
  DEPS base
)

lichii_test(message SOURCES message.test.cpp DEPS session)
lichii_test(c11 SOURCES c11.test.c c11.test.cpp DEPS session)
lichii_fuzzer(message SOURCES message.fuzz.cpp DEPS session)

lichii_add_folders(.)
