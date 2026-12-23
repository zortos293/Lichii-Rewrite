lichii_test(guest SOURCES guest.test.cpp DEPS gpu/nvn/guest gpu/shader/snx cpu/core os/kernel/memory
  LINK SPIRV-Tools-static)

if(BUILD_TESTING AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_file(LICHII_LAVAPIPE_ICD NAMES lvp_icd.json "lvp_icd.${CMAKE_SYSTEM_PROCESSOR}.json"
    PATHS /usr/share/vulkan/icd.d REQUIRED)
  lichii_program(test-nvn-clear SOURCES clear.test.cpp
    DEPS gpu/nvn/guest gpu/shader/snx gpu/vk/renderer cpu/core os/kernel/memory LINK Catch2::Catch2WithMain xcb)
  add_test(NAME tests/nvn/readback
    COMMAND xvfb-run -a -s "-noreset -screen 0 640x480x24" $<TARGET_FILE:test-nvn-clear>)
  set_tests_properties(tests/nvn/readback PROPERTIES ENVIRONMENT "VK_DRIVER_FILES=${LICHII_LAVAPIPE_ICD}"
    FAIL_REGULAR_EXPRESSION "Validation Error;SYNC-HAZARD" TIMEOUT 30)
endif()

if(BUILD_TESTING AND LICHII_AMBERLITH_NRO AND NOT CMAKE_SYSTEM_NAME STREQUAL "Android")
  file(SHA256 "${LICHII_AMBERLITH_NRO}" digest)
  if(NOT digest STREQUAL "ffc37a1fc0d219eafcfe3fc857f356e3364307360f660b2c55ad01c314687b52")
    message(FATAL_ERROR "The NVN call sites require Amberlith 1.32.0, 21c75b5")
  endif()
  configure_file("${LICHII_AMBERLITH_NRO}" amberlith.nro COPYONLY)
  add_test(NAME tests/nvn/amberlith COMMAND test-tests-nvn-guest "[.amberlith]")
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_test(NAME tests/nvn/clear
      COMMAND xvfb-run -a -s "-noreset -screen 0 640x480x24" $<TARGET_FILE:test-nvn-clear> "[.amberlith]")
    set_tests_properties(tests/nvn/clear PROPERTIES ENVIRONMENT "VK_DRIVER_FILES=${LICHII_LAVAPIPE_ICD}"
      FAIL_REGULAR_EXPRESSION "Validation Error;SYNC-HAZARD" TIMEOUT 30)
  endif()
endif()
