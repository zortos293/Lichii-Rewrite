lichii_use_qt()
lichii_program(test-overlay-frontend SOURCES frontend.cpp DEPS host/overlay/quick LINK volk::volk)
target_include_directories(test-overlay-frontend PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
