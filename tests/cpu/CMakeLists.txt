set(memory memory_posix.cpp)
if(WIN32)
  set(memory memory_windows.cpp)
endif()

lichii_test(contract SOURCES contract.cpp fake.cpp ${memory} DEPS cpu cpu/testing)
lichii_test(recompiler SOURCES recompiler.cpp confinement.cpp ${memory} DEPS cpu cpu/core cpu/snx cpu/testing)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # Assemble the guest on either host with the pinned LLVM tools.
  get_filename_component(bin "${CMAKE_C_COMPILER}" DIRECTORY)
  foreach(guest guest litmus)
    if(guest STREQUAL "litmus")
      set(source litmus.S)
    else()
      set(source guest.c)
    endif()
    add_custom_command(OUTPUT ${guest}.bin ${guest}.sym
      COMMAND "${CMAKE_C_COMPILER}" --target=aarch64-none-elf -O2 -ffreestanding -nostdlib
        -mno-outline-atomics -march=armv8-a -fuse-ld=lld -Wl,-Ttext=0x8000000,-e,0
        "${CMAKE_CURRENT_SOURCE_DIR}/${source}" -o ${guest}.elf
      COMMAND "${bin}/llvm-objcopy" -O binary ${guest}.elf ${guest}.bin
      COMMAND "${bin}/llvm-nm" --defined-only ${guest}.elf > ${guest}.sym
      DEPENDS ${source}
      VERBATIM)
  endforeach()
  lichii_test(programs SOURCES programs.cpp memory_posix.cpp guest.bin guest.sym litmus.bin litmus.sym
    DEPS cpu cpu/testing cpu/core)
  set_tests_properties(tests/cpu/programs PROPERTIES TIMEOUT 120)
endif()
