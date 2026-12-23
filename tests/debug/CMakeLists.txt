if(CMAKE_SYSTEM_NAME STREQUAL "Android")
  return()
endif()

lichii_program(test-debug-fixture SOURCES fixture.cpp DEPS debug session/core)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME tests/debug/fixture COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/check.py"
  ${CMAKE_CROSSCOMPILING_EMULATOR} "$<TARGET_FILE:test-debug-fixture>")
set_tests_properties(tests/debug/fixture PROPERTIES TIMEOUT 90)
