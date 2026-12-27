if(BUILD_TESTING AND (WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux"))
  add_custom_command(OUTPUT reader.nro
    COMMAND "${CMAKE_C_COMPILER}" --target=aarch64-none-elf -c "${CMAKE_CURRENT_SOURCE_DIR}/reader.s" -o reader.o
    COMMAND "${CMAKE_OBJCOPY}" -O binary -j .text reader.o reader.nro
    DEPENDS reader.s VERBATIM)
  lichii_test(controllers SOURCES controllers.test.cpp reader.nro DEPS session/core session/transport host/input
    LINK SDL3::SDL3-static)
  file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/runner.inc" CONTENT
    "constexpr auto kRunner = \"../../apps/run/$<TARGET_FILE_NAME:lichii-run>\";\n")
  target_include_directories(test-tests-session-input-controllers PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
  add_dependencies(test-tests-session-input-controllers lichii-run)
  set_tests_properties(tests/session-input/controllers PROPERTIES
    ENVIRONMENT "SDL_AUDIO_DRIVER=dummy;SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT=0x1234/0x4321"
    TIMEOUT 60)

  if(LICHII_DESKTOP AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    lichii_program(test-pad-worker SOURCES pad-worker.cpp "${PROJECT_SOURCE_DIR}/apps/run/server.cpp"
      DEPS session/core session/transport host/input LINK SDL3::SDL3-static)
    set_target_properties(test-pad-worker PROPERTIES OUTPUT_NAME lichii-run
      RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/desktop")
  endif()
endif()
