if(NOT LICHII_DESKTOP)
  return()
endif()

lichii_use_qt()
find_package(Qt6 6.12 REQUIRED COMPONENTS Quick Test)
qt_standard_project_setup(REQUIRES 6.12)

# qmllint finds a module by a folder named like it.
set(QT_QML_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/qml")

qt_add_library(lichii-desktop-ui STATIC)
target_include_directories(lichii-desktop-ui PRIVATE "${PROJECT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
lichii_link(lichii-desktop-ui QT base session session/transport settings)
target_link_libraries(lichii-desktop-ui PRIVATE Qt6::Quick)
target_compile_definitions(lichii-desktop-ui PRIVATE QT_NO_KEYWORDS)
qt_add_qml_module(lichii-desktop-ui
  URI Lichii.Desktop
  VERSION 1.0
  SOURCES desktop.cpp desktop.hpp
  QML_FILES Main.qml Landscape.qml Preferences.qml ActionButton.qml SearchBox.qml
)

foreach(name "Alpine Signal" "Blue Hour" "Comet Trail" "Driftwood" "Ember Lake" "Far Orbit" "Glass Peaks")
  file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/samples/${name}.bin" CONTENT "Lichii test: ${name}\n")
endforeach()

qt_add_executable(lichii-desktop WIN32 main.cpp)
add_dependencies(lichii-desktop lichii-run)
lichii_link(lichii-desktop QT base)
target_link_libraries(lichii-desktop PRIVATE Qt6::Quick lichii-desktop-uiplugin)

if(BUILD_TESTING)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  set(guests "${PROJECT_BINARY_DIR}/tests/session/romfs.bin")
  set(fixtures main.npdm rtld main unmounted "plain data.romfs")
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    list(APPEND guests "${PROJECT_BINARY_DIR}/tests/session-gpu/window.nro")
    list(APPEND fixtures present subsdk3)
  endif()
  file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/fixture")
  list(TRANSFORM fixtures PREPEND "fixture/")
  add_custom_command(OUTPUT ${fixtures}
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/exefs.py" ${guests}
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/fixture"
    DEPENDS exefs.py "${PROJECT_SOURCE_DIR}/tests/session/application.py" ${guests} VERBATIM)
  add_custom_target(desktop-exefs DEPENDS ${fixtures})
  add_dependencies(desktop-exefs session-romfs)

  qt_add_executable(test-apps-desktop-window window.test.cpp)
  add_dependencies(test-apps-desktop-window lichii-run desktop-exefs)
  lichii_link(test-apps-desktop-window QT base settings)
  target_link_libraries(test-apps-desktop-window PRIVATE Qt6::Quick Qt6::Test lichii-desktop-uiplugin)
  set_target_properties(test-apps-desktop-window PROPERTIES WIN32_EXECUTABLE OFF)
  # An argument, because Wine hides every QT_ variable from Windows programs.
  add_test(NAME apps/desktop/window COMMAND test-apps-desktop-window -platform offscreen)

  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_dependencies(desktop-exefs test-session-window)
    qt_add_executable(test-apps-desktop-surface surface.test.cpp)
    add_dependencies(test-apps-desktop-surface lichii-run desktop-exefs)
    lichii_link(test-apps-desktop-surface QT base)
    target_link_libraries(test-apps-desktop-surface PRIVATE Qt6::Quick Qt6::Test lichii-desktop-uiplugin)
    add_test(NAME apps/desktop/surface
      COMMAND xvfb-run -a -s "-noreset -screen 0 1440x900x24" $<TARGET_FILE:test-apps-desktop-surface> -platform xcb)
    set_tests_properties(apps/desktop/surface PROPERTIES
      WORKING_DIRECTORY "${PROJECT_BINARY_DIR}/tests/session-gpu"
      ENVIRONMENT "VK_DRIVER_FILES=${LICHII_LAVAPIPE_ICD};SDL_AUDIO_DRIVER=dummy"
      FAIL_REGULAR_EXPRESSION "Validation Error;SYNC-HAZARD" TIMEOUT 60)

    qt_add_executable(test-apps-desktop-pad pad.test.cpp)
    add_dependencies(test-apps-desktop-pad test-pad-worker test-session-window)
    set_target_properties(test-apps-desktop-pad PROPERTIES
      RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/tests/session-input/desktop")
    lichii_link(test-apps-desktop-pad QT base)
    target_link_libraries(test-apps-desktop-pad PRIVATE Qt6::Quick Qt6::Test lichii-desktop-uiplugin)
    add_test(NAME apps/desktop/pad
      COMMAND xvfb-run -a -s "-noreset -screen 0 1440x900x24" $<TARGET_FILE:test-apps-desktop-pad> -platform xcb)
    set_tests_properties(apps/desktop/pad PROPERTIES
      WORKING_DIRECTORY "${PROJECT_BINARY_DIR}/tests/session-gpu"
      ENVIRONMENT "VK_DRIVER_FILES=${LICHII_LAVAPIPE_ICD};SDL_AUDIO_DRIVER=dummy;SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT=0x1234/0x4321"
      FAIL_REGULAR_EXPRESSION "Validation Error;SYNC-HAZARD" TIMEOUT 60)
  endif()

  # The contracts, compiled with the C++ library that Qt uses.
  qt_add_executable(test-apps-desktop-contracts contracts.test.cpp)
  lichii_link(test-apps-desktop-contracts QT base session settings)
  target_link_libraries(test-apps-desktop-contracts PRIVATE Qt6::Test)
  set_target_properties(test-apps-desktop-contracts PROPERTIES WIN32_EXECUTABLE OFF)
  add_test(NAME apps/desktop/contracts COMMAND test-apps-desktop-contracts)

  set(tests apps/desktop/window apps/desktop/contracts)
  if(WIN32)
    if(CMAKE_HOST_WIN32)
      set_property(TEST ${tests} PROPERTY ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${LICHII_QT_WINDOWS}/bin")
    else()
      set_property(TEST ${tests} PROPERTY ENVIRONMENT "WINEPATH=${LICHII_QT_WINDOWS}/bin")
    endif()
  endif()
endif()
