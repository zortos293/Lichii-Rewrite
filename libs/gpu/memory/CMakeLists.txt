lichii_library(SOURCES tracker.cpp DEPS base cpu/fault gpu/draw_state gpu/memory/protection)
lichii_test(tracker SOURCES tracker.test.cpp DEPS gpu/memory os/kernel/memory gpu/nvn/objects)
lichii_add_folders(.)
