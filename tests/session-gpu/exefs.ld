ENTRY(Start)
SECTIONS {
    .rtld 0 : { KEEP(*(.rtld)) }
    .main 0x10000 : { KEEP(*(.main)) *(.text*) }
    .rodata 0x20000 : { *(.rodata*) }
    .data 0x30000 : { KEEP(*(.state)) *(.data*) }
    storage = 0x40000;
    .provider 0x50000 : { KEEP(*(.provider)) }
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
