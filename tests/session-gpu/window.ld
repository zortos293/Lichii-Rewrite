ENTRY(Boot)
SECTIONS {
    .text 0 : {
        KEEP(*(.header))
        *(.text*)
    }
    .rodata 0x10000 : {
        *(.rodata*)
        hash = .;
        LONG(1) LONG(2) LONG(1) LONG(0) LONG(0)
        . = ALIGN(8);
        symbols = .;
        QUAD(0) QUAD(0) QUAD(0)
        LONG(1) LONG(0x10012) QUAD(Bootstrap) QUAD(4)
        KEEP(*(.strings))
    }
    .mode 0x1fffc : { KEEP(*(.mode)) }
    .data 0x20000 : { KEEP(*(.tags)) *(.data*) }
    .pixels 0x30000 : { KEEP(*(.pixels)) }
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
