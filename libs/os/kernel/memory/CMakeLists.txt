if(WIN32)
  set(vm vm_windows.cpp)
  set(system_lib mincore)
  set_source_files_properties(vm_windows.cpp PROPERTIES COMPILE_DEFINITIONS
    "_WIN32_WINNT=0x0a00;NTDDI_VERSION=0x0a000006")
else()
  set(vm vm_posix.cpp)
  if(APPLE)
    list(APPEND vm section_apple.cpp)
  else()
    list(APPEND vm section_linux.cpp)
  endif()
endif()

lichii_library(
  SOURCES memory.cpp views.cpp ${vm}
  DEPS base os/kernel
  LINK ${system_lib}
)
lichii_test(memory SOURCES memory.test.cpp accounting.test.cpp views.test.cpp DEPS os/kernel/memory)
