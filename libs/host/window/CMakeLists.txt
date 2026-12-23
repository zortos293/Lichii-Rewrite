lichii_add_folders(.)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(XCB REQUIRED IMPORTED_TARGET xcb xcb-randr)
  pkg_check_modules(WAYLAND REQUIRED IMPORTED_TARGET wayland-client)
  pkg_get_variable(protocols wayland-protocols pkgdatadir)
  find_program(scanner wayland-scanner REQUIRED)
  set(xml "${protocols}/stable/xdg-shell/xdg-shell.xml")
  add_custom_command(OUTPUT xdg-shell-client-protocol.h xdg-shell.c
    COMMAND "${scanner}" client-header "${xml}" xdg-shell-client-protocol.h
    COMMAND "${scanner}" private-code "${xml}" xdg-shell.c
    DEPENDS "${xml}" VERBATIM)
  set(sources x11.cpp wayland.cpp xdg-shell-client-protocol.h xdg-shell.c)
  set(links PkgConfig::XCB PkgConfig::WAYLAND)
elseif(WIN32)
  set(sources win32.cpp)
  set(links user32)
  set_source_files_properties(win32.cpp PROPERTIES COMPILE_DEFINITIONS "_WIN32_WINNT=0x0A00")
elseif(ANDROID)
  set(sources android.cpp)
  set(links android)
endif()

lichii_library(SOURCES window.cpp ${sources} DEPS base host/window/native session LINK ${links})
target_include_directories(lichii-host-window SYSTEM PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

if(BUILD_TESTING)
  add_subdirectory("${PROJECT_SOURCE_DIR}/tests/host/window" "${PROJECT_BINARY_DIR}/tests/host/window")
endif()
