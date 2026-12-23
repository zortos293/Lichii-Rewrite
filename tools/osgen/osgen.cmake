# lichii_osgen(ipc|svc|results OUTPUTS variable FILES a.swipc ... SOURCES a.swipc.cpp ...)
#   FILES are below libs/, SOURCES are the .cpp files that osgen writes. A header is found below its definition's
#   path: #include "os/service/sm/sm.swipc.hpp".
include_guard(GLOBAL)
find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
set(LICHII_OSGEN "${CMAKE_CURRENT_LIST_DIR}")

function(lichii_osgen kind)
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "OUTPUTS" "FILES;SOURCES")
  set(out "${PROJECT_BINARY_DIR}/generated")
  list(TRANSFORM arg_SOURCES PREPEND "${out}/" OUTPUT_VARIABLE sources)
  set(headers "")
  foreach(file IN LISTS arg_FILES)
    list(APPEND headers "${out}/${file}.hpp")
  endforeach()
  list(TRANSFORM arg_FILES PREPEND "${PROJECT_SOURCE_DIR}/libs/" OUTPUT_VARIABLE inputs)
  file(GLOB tool CONFIGURE_DEPENDS "${LICHII_OSGEN}/*.py")
  add_custom_command(
    OUTPUT ${headers} ${sources}
    COMMAND "${Python3_EXECUTABLE}" -B "${LICHII_OSGEN}/osgen.py" ${kind}
      --root "${PROJECT_SOURCE_DIR}/libs" --out "${out}" ${arg_FILES}
    DEPENDS ${inputs} ${tool}
    COMMENT "Generating C++ from the ${kind} definitions"
    VERBATIM)
  set(${arg_OUTPUTS} ${headers} ${sources} PARENT_SCOPE)
endfunction()
