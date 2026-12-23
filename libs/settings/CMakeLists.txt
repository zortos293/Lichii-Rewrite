lichii_dependency(tomlplusplus)
lichii_library(FRONTEND SOURCES store.cpp DEPS base LINK tomlplusplus::tomlplusplus)
foreach(target lichii-settings lichii-settings-qt)
  if(TARGET ${target})
    target_compile_options(${target} PUBLIC -fconstexpr-steps=4000000)
  endif()
endforeach()

lichii_test(setting SOURCES setting.test.cpp DEPS settings)

if(BUILD_TESTING AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_test(NAME libs/settings/duplicate-key WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    COMMAND "${CMAKE_CXX_COMPILER}" -std=c++26 -stdlib=libc++ -fsyntax-only "-I${PROJECT_SOURCE_DIR}/libs"
      duplicate_key.fail.cpp)
  set_tests_properties(libs/settings/duplicate-key PROPERTIES
    PASS_REGULAR_EXPRESSION "two settings share the key test.same")
endif()
