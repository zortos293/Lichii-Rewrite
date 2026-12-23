find_package(Python3 REQUIRED COMPONENTS Interpreter)

add_test(NAME tests/lint/repository COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/lint/lint.py")
add_test(NAME tests/lint/planted-violations
  COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/lint/test_lint.py")
