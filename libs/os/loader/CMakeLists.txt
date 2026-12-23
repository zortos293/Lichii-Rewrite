lichii_dependency(lz4)
lichii_dependency(picosha2)
lichii_dependency(zstd)
find_package(Python3 REQUIRED COMPONENTS Interpreter)

set(decoder "${CMAKE_CURRENT_BINARY_DIR}/zbic_decoder.c")
add_custom_command(OUTPUT "${decoder}"
  COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/zbic.py" "${zstd_SOURCE_DIR}" "${decoder}"
  DEPENDS zbic.py "${LICHII_CPMFILE}"
  VERBATIM)
add_library(lichii-zbic STATIC "${decoder}")

lichii_library(SOURCES entries.cpp loader.cpp zbic.cpp DEPS base os/fs/container os/kernel/memory cpu)
target_link_libraries(lichii-os-loader PRIVATE lichii-zbic lz4_static picosha2)

lichii_test(loader SOURCES loader.test.cpp DEPS os/loader host/thread LINK picosha2 lz4_static)
