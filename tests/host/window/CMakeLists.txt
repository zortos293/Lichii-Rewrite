lichii_test(headless SOURCES headless.test.cpp DEPS host/window)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_package(PNG REQUIRED)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  lichii_program(test-window-x11 SOURCES x11.test.cpp DEPS host/window LINK Catch2::Catch2WithMain)
  add_test(NAME tests/host/window/x11 COMMAND xvfb-run -a -s "-noreset -screen 0 1280x800x24"
    "${CMAKE_COMMAND}" -E env --unset=WAYLAND_SOCKET WAYLAND_DISPLAY=/nonexistent $<TARGET_FILE:test-window-x11>)

  lichii_program(test-window-wayland SOURCES wayland.test.cpp DEPS host/window
    LINK Catch2::Catch2WithMain PNG::PNG)
  add_test(NAME tests/host/window/wayland COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/weston.py" $<TARGET_FILE:test-window-wayland>)
elseif(WIN32)
  lichii_program(test-window-win32 SOURCES win32.test.cpp DEPS host/window LINK Catch2::Catch2WithMain gdi32)
  lichii_program(window-process SOURCES process.cpp DEPS host/window)
  if(CMAKE_HOST_WIN32)
    add_test(NAME tests/host/window/win32 COMMAND test-window-win32)
  else()
    add_test(NAME tests/host/window/win32 COMMAND xvfb-run -a "${CMAKE_CROSSCOMPILING_EMULATOR}"
      $<TARGET_FILE:test-window-win32>)
    set_tests_properties(tests/host/window/win32 PROPERTIES
      ENVIRONMENT "WINEPREFIX=${CMAKE_CURRENT_BINARY_DIR}/wine-prefix")
  endif()
endif()
