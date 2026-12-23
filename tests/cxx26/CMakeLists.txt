if(LICHII_SANITIZE)
  return()
endif()

find_package(Python3 REQUIRED COMPONENTS Interpreter)

# lichii_cxx26_probes(column [extra arguments of run.py ...])
function(lichii_cxx26_probes column)
  add_test(NAME tests/cxx26/${column} COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run.py"
    --column ${column} --compiler "${CMAKE_CXX_COMPILER}" ${ARGN})
  set_tests_properties(tests/cxx26/${column} PROPERTIES PROCESSORS 4 TIMEOUT 1200)
endfunction()

string(STRIP "${CMAKE_CXX_FLAGS} ${CMAKE_EXE_LINKER_FLAGS}" flags)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  lichii_cxx26_probes(linux "--flags=${flags}" "--libs=${CMAKE_CXX_STANDARD_LIBRARIES}")
  # What the desktop app gets: the same compiler with the libstdc++ of Ubuntu 24.04.
  include(CheckCXXSourceCompiles)
  set(CMAKE_REQUIRED_FLAGS -stdlib=libstdc++)
  set(CMAKE_REQUIRED_LIBRARIES stdc++)
  check_cxx_source_compiles("#include <version>\nstatic_assert(_GLIBCXX_RELEASE == 14);\nint main() {}"
    LICHII_HAS_LIBSTDCXX_14)
  if(LICHII_HAS_LIBSTDCXX_14)
    lichii_cxx26_probes(linux-qt "--flags=-stdlib=libstdc++ -fuse-ld=lld")
  endif()
elseif(WIN32)
  set(emulator "")
  if(CMAKE_CROSSCOMPILING_EMULATOR)
    set(emulator "--emulator=${CMAKE_CROSSCOMPILING_EMULATOR}")
  endif()
  lichii_cxx26_probes(windows --suffix=.exe --flags=-static ${emulator})
elseif(ANDROID)
  lichii_cxx26_probes(android --build-only
    "--flags=--target=${CMAKE_CXX_COMPILER_TARGET} --sysroot=${CMAKE_SYSROOT} ${flags}"
    "--libs=${CMAKE_CXX_STANDARD_LIBRARIES}")
elseif(APPLE)
  lichii_cxx26_probes(macos "--flags=${flags} -isysroot ${CMAKE_OSX_SYSROOT}"
    "--libs=${CMAKE_CXX_STANDARD_LIBRARIES}")
endif()
