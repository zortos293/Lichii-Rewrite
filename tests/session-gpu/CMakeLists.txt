if(BUILD_TESTING AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_custom_command(OUTPUT guest.nro
    COMMAND "${CMAKE_C_COMPILER}" --target=aarch64-none-elf -c "${CMAKE_CURRENT_SOURCE_DIR}/guest.s" -o guest.o
    COMMAND "${CMAKE_OBJCOPY}" -O binary -j .text guest.o guest.nro
    DEPENDS guest.s VERBATIM)
  lichii_test(graphics SOURCES graphics.test.cpp guest.nro DEPS session/core)
  set_tests_properties(tests/session-gpu/graphics PROPERTIES
    ENVIRONMENT "VK_DRIVER_FILES=${LICHII_LAVAPIPE_ICD}"
    FAIL_REGULAR_EXPRESSION "Validation Error;SYNC-HAZARD" TIMEOUT 60)
  if(LICHII_AMBERLITH_NRO)
    configure_file("${LICHII_AMBERLITH_NRO}" amberlith.nro COPYONLY)
    add_test(NAME tests/session-gpu/exports COMMAND test-tests-session-gpu-graphics "[.exports]")
  endif()
endif()
