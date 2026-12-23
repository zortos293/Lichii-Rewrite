if(BUILD_TESTING AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_custom_command(OUTPUT guest.nro
    COMMAND "${CMAKE_C_COMPILER}" --target=aarch64-none-elf -c "${CMAKE_CURRENT_SOURCE_DIR}/guest.s" -o guest.o
    COMMAND "${CMAKE_OBJCOPY}" -O binary -j .text guest.o guest.nro
    DEPENDS guest.s VERBATIM)
  lichii_test(graphics SOURCES graphics.test.cpp guest.nro DEPS session/core)
  set_tests_properties(tests/session-gpu/graphics PROPERTIES
    ENVIRONMENT "VK_DRIVER_FILES=${LICHII_LAVAPIPE_ICD}"
    FAIL_REGULAR_EXPRESSION "Validation Error;SYNC-HAZARD" TIMEOUT 60)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_custom_command(OUTPUT exefs.bin
    COMMAND "${CMAKE_CXX_COMPILER}" --target=aarch64-none-elf "--ld-path=${CMAKE_LINKER}" -std=c++26 -Oz -ffreestanding
      -fno-exceptions -fno-rtti -nostdlib -Wl,--oformat=binary "-Wl,-T,${CMAKE_CURRENT_SOURCE_DIR}/exefs.ld"
      "${CMAKE_CURRENT_SOURCE_DIR}/exefs.s" "${CMAKE_CURRENT_SOURCE_DIR}/exefs.guest.cpp" -o exefs.bin
    DEPENDS exefs.s exefs.guest.cpp exefs.ld VERBATIM)
  add_custom_target(session-gpu-exefs ALL DEPENDS exefs.bin)
  add_test(NAME tests/session-gpu/exefs
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/exefs.py" "$<TARGET_FILE:lichii-run>")
  set_tests_properties(tests/session-gpu/exefs PROPERTIES
    ENVIRONMENT "VK_DRIVER_FILES=${LICHII_LAVAPIPE_ICD}"
    FAIL_REGULAR_EXPRESSION "Validation Error;SYNC-HAZARD" TIMEOUT 90)
  add_custom_command(OUTPUT window.nro
    COMMAND "${CMAKE_CXX_COMPILER}" --target=aarch64-none-elf "--ld-path=${CMAKE_LINKER}" -std=c++26 -Oz -ffreestanding
      -fno-exceptions -fno-rtti -nostdlib -Wl,--oformat=binary "-Wl,-T,${CMAKE_CURRENT_SOURCE_DIR}/window.ld"
      "${CMAKE_CURRENT_SOURCE_DIR}/window.s" "${CMAKE_CURRENT_SOURCE_DIR}/window.guest.cpp" -o window.nro
    DEPENDS window.s window.guest.cpp window.ld VERBATIM)
  lichii_program(test-session-window SOURCES window.test.cpp window.nro
    DEPS session/core LINK Catch2::Catch2WithMain xcb)
  add_test(NAME tests/session-gpu/window
    COMMAND xvfb-run -a -s "-noreset -screen 0 640x480x24" $<TARGET_FILE:test-session-window>)
  add_test(NAME tests/session-gpu/window-cli
    COMMAND xvfb-run -a -s "-noreset -screen 0 1280x720x24"
      "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/window.py" "$<TARGET_FILE:lichii-run>")
  set_tests_properties(tests/session-gpu/window tests/session-gpu/window-cli PROPERTIES
    ENVIRONMENT "VK_DRIVER_FILES=${LICHII_LAVAPIPE_ICD}"
    FAIL_REGULAR_EXPRESSION "Validation Error;SYNC-HAZARD" TIMEOUT 90)
  if(LICHII_AMBERLITH_NRO)
    configure_file("${LICHII_AMBERLITH_NRO}" amberlith.nro COPYONLY)
    add_test(NAME tests/session-gpu/exports COMMAND test-tests-session-gpu-graphics "[.exports]")
  endif()
endif()
