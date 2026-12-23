.text
rtld:
    cbnz x0, fault
    cbz w1, fault
    svc #0xc
    cbnz w0, fault
    cmp w1, #33
    b.ne fault
    svc #0x10
    cmp w0, #2
    b.ne fault
    mov w20, #17
    b main
fault:
    brk #1

.org 0x10000
main:
    mov w1, #18
    mov w2, #-32767
    mov x3, #0
    svc #0x29
    cbnz w0, fault
    mov x4, #0x1234
    movk x4, #1, lsl #32
    cmp x1, x4
    b.ne fault
    mov w1, #6
    mov w2, #-32767
    mov x3, #0
    svc #0x29
    cbnz w0, fault
    lsr x1, x1, #20
    mov x4, #4916
    cmp x1, x4
    b.ne fault
    bl subsdk3
    cmp w20, #42
    b.ne fault
    svc #7
    brk #2

.org 0x20000
subsdk3:
    add w20, w20, #4
    b sdk

.org 0x30000
sdk:
    lsl w20, w20, #1
    ret
.org 0x40000
