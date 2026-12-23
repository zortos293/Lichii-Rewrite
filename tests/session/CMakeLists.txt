if(CMAKE_SYSTEM_NAME STREQUAL "Android")
  return()
endif()

set(platform posix.cpp)
if(WIN32)
  set(platform windows.cpp)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  list(APPEND platform linux.cpp)
else()
  list(APPEND platform apple.cpp)
endif()

file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/fake input.bin" "synthetic")
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/programs.inc" CONTENT
  "constexpr auto kRunner = \"../../apps/run/$<TARGET_FILE_NAME:lichii-run>\";\nconstexpr auto kFrontend = \"./$<TARGET_FILE_NAME:test-frontend>\";\n")

lichii_program(test-frontend SOURCES frontend.cpp DEPS session/transport)
target_include_directories(test-frontend PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
lichii_test(lifecycle SOURCES lifecycle.test.cpp ${platform} DEPS session/core session/transport)
target_include_directories(test-tests-session-lifecycle PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
add_dependencies(test-tests-session-lifecycle lichii-run test-frontend)

find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME tests/session/headless COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/headless.py"
  ${CMAKE_CROSSCOMPILING_EMULATOR} "$<TARGET_FILE:lichii-run>")
set_tests_properties(tests/session/headless tests/session/lifecycle PROPERTIES TIMEOUT 120)

add_custom_command(OUTPUT exefs.bin
  COMMAND "${CMAKE_C_COMPILER}" --target=aarch64-none-elf -c "${CMAKE_CURRENT_SOURCE_DIR}/exefs.s" -o exefs.o
  COMMAND "${CMAKE_OBJCOPY}" -O binary -j .text exefs.o exefs.bin
  DEPENDS exefs.s VERBATIM)
add_custom_target(session-exefs ALL DEPENDS exefs.bin)
add_test(NAME tests/session/exefs COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/exefs.py"
  ${CMAKE_CROSSCOMPILING_EMULATOR} "$<TARGET_FILE:lichii-run>")
set_tests_properties(tests/session/exefs PROPERTIES TIMEOUT 120)
