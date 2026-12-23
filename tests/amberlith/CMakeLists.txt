find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME tests/amberlith/comparator
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_driver.py")

if(NOT TARGET lichii-run OR CMAKE_SYSTEM_NAME STREQUAL "Android")
  return()
endif()

add_test(NAME tests/amberlith/launcher
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/probe.py"
    ${CMAKE_CROSSCOMPILING_EMULATOR} "$<TARGET_FILE:lichii-run>")
set_tests_properties(tests/amberlith/launcher PROPERTIES TIMEOUT 120)

set(LICHII_AMBERLITH_NRO "" CACHE FILEPATH "Pinned public Switch 1 Amberlith NRO for guest tests")
foreach(group os nvn)
  set(test tests/amberlith/guest-${group})
  if(LICHII_AMBERLITH_NRO)
    add_test(NAME ${test}
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/amberlith.py"
        run --group ${group} --nro "${LICHII_AMBERLITH_NRO}"
        ${CMAKE_CROSSCOMPILING_EMULATOR} "$<TARGET_FILE:lichii-run>")
    set_tests_properties(${test} PROPERTIES TIMEOUT 960)
  else()
    add_test(NAME ${test} COMMAND "${CMAKE_COMMAND}" -E echo "Guest disabled: no LICHII_AMBERLITH_NRO")
    set_tests_properties(${test} PROPERTIES SKIP_REGULAR_EXPRESSION "Guest disabled:")
  endif()
endforeach()
