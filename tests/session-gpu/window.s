.section .header,"ax"
    b Boot
    .word 0x80
    .ascii "HOMEBREWNRO0"
    .word 0, 0x40000, 0
    .word 0, 0x10000, 0x10000, 0x10000, 0x20000, 0x20000
.org 0x80
    .ascii "MOD0"
    .word 0x20000 - 0x80
.global Bootstrap
Bootstrap:
    brk #1
.section .strings,"a"
.global strings, strings_end
strings: .asciz "\0nvnBootstrapLoader"
strings_end:
.section .tags,"aw"
    .quad 4, hash, 5, strings, 6, symbols
    .quad 10, strings_end - strings, 11, 24, 0, 0
.section .mode,"a"
.global mode
mode: .word 0
.section .pixels,"aw"
.global pixels
pixels:
    .fill 8192, 4, 0xff00ff00
    .fill 8192, 4, 0xffff0000
