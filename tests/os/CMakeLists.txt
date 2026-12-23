find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
add_test(NAME tests/os/osgen
  COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/osgen/layout_test.py")
lichii_test(contract SOURCES contract.test.cpp DEPS os)
