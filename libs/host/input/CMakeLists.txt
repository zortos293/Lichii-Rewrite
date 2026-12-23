lichii_dependency(sdl3)
lichii_library(
  SOURCES bluetooth.cpp hub.cpp profile.cpp sdl.cpp switch2.cpp
  DEPS base host
)
target_link_libraries(lichii-host-input PRIVATE SDL3::SDL3-static)
if(WIN32)
  target_sources(lichii-host-input PRIVATE gatt_windows.cpp)
  set_source_files_properties(gatt_windows.cpp PROPERTIES COMPILE_DEFINITIONS _WIN32_WINNT=0x0a00)
  target_link_libraries(lichii-host-input PRIVATE runtimeobject)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(GIO IMPORTED_TARGET gio-2.0)
  endif()
  if(TARGET PkgConfig::GIO)
    target_sources(lichii-host-input PRIVATE gatt_linux.cpp)
    target_compile_definitions(lichii-host-input PRIVATE LICHII_BLUEZ)
    target_link_libraries(lichii-host-input PRIVATE PkgConfig::GIO)
  endif()
endif()

lichii_test(input SOURCES hub.test.cpp sdl.test.cpp switch2.test.cpp DEPS host/input LINK SDL3::SDL3-static)
lichii_fuzzer(switch2 SOURCES switch2.fuzz.cpp DEPS host/input)
