# Each case configures a small project whose cpmfile.json entry must be refused, or accepted.
set(archive "${CMAKE_CURRENT_BINARY_DIR}/package.tar.gz")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/package/CMakeLists.txt" "add_library(package INTERFACE)\n")
execute_process(COMMAND "${CMAKE_COMMAND}" -E tar czf "${archive}" package
  WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" COMMAND_ERROR_IS_FATAL ANY)
file(SHA512 "${archive}" right)
string(REPEAT "0" 128 wrong)

function(dependency_case name hash_field expected)
  set(directory "${CMAKE_CURRENT_BINARY_DIR}/${name}")
  file(WRITE "${directory}/cpmfile.json"
    "{ \"package\": { \"url\": \"file://${archive}\", \"version\": \"1\"${hash_field} } }\n")
  configure_file(project.cmake.in "${directory}/CMakeLists.txt" @ONLY)
  add_test(NAME tests/dependencies/${name}
    COMMAND "${CMAKE_COMMAND}" -S "${directory}" -B "${directory}/build" --fresh
      "-DLICHII_ARCHIVES=${directory}/archives" -G "${CMAKE_GENERATOR}" "-DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}")
  set_tests_properties(tests/dependencies/${name} PROPERTIES PASS_REGULAR_EXPRESSION "${expected}")
endfunction()

dependency_case(right-hash ", \"hash\": \"${right}\"" "dependency accepted")
dependency_case(wrong-hash ", \"hash\": \"${wrong}\"" "HASH mismatch")
dependency_case(missing-hash "" "package has no SHA-512 hash")
