include("${PROJECT_SOURCE_DIR}/tools/osgen/osgen.cmake")

file(GLOB registrations CONFIGURE_DEPENDS RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}" "service/*/register.hpp")
set(includes "")
set(calls "")
set(families "")
foreach(header IN LISTS registrations)
  cmake_path(GET header PARENT_PATH folder)
  cmake_path(GET folder FILENAME family)
  list(APPEND families "lichii-os-service-${family}")
  string(APPEND includes "#include \"os/${header}\"\n")
  string(APPEND calls "    ${family}::Register(registry);\n")
endforeach()
set(install "${PROJECT_BINARY_DIR}/generated/os/service/install.cpp")
configure_file(install.cpp.in "${install}" @ONLY)

lichii_library(SOURCES "${install}" DEPS base os/service os/svc LINK ${families})

lichii_add_folders(.)
