if(WIN32)
  set(vm vm_windows.cpp)
  set(system_lib mincore)
  set(host_test vm_windows.test.cpp)
  set_source_files_properties(vm_windows.cpp PROPERTIES COMPILE_DEFINITIONS
    "_WIN32_WINNT=0x0a00;NTDDI_VERSION=0x0a000006")
else()
  set(vm vm_posix.cpp)
  if(APPLE)
    list(APPEND vm section_apple.cpp)
  elseif(CMAKE_SYSTEM_NAME STREQUAL "Android")
    list(APPEND vm section_android.cpp)
    set(system_lib android)
  else()
    list(APPEND vm section_linux.cpp)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
      set(host_test vm_linux.test.cpp)
    endif()
  endif()
endif()

lichii_library(
  SOURCES memory.cpp views.cpp ${vm}
  DEPS base os/kernel
  LINK ${system_lib}
)
lichii_test(memory SOURCES memory.test.cpp accounting.test.cpp views.test.cpp ${host_test} DEPS os/kernel/memory)
