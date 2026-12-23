lichii_library(SOURCES objects.cpp DEPS base gpu/nvn)
lichii_test(objects SOURCES objects.test.cpp DEPS gpu/nvn/objects)
