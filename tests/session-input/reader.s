.text
    b entry
.org 0x10
    .ascii "NRO0"
    .word 0, 0x30000, 0
    .word 0, 0x10000, 0x10000, 0x10000, 0x20000, 0x10000
.org 0x80
entry:
    mrs x19, tpidrro_el0
    adr x1, port
    svc #0x1f
    cbnz w0, ipc_error
    mov w0, w1
    adr x1, open_hid
    bl request
    ldr w20, [x19, #12]
    mov w0, w20
    adr x1, create_resource
    bl request
    ldr w0, [x19, #12]
    adr x1, copy_memory
    bl request
    ldr w0, [x19, #12]
    mov x1, #0x20000
    mov x2, #0x40000
    mov w3, #1
    svc #0x13
    cbnz w0, map_error
    mov w0, w20
    adr x1, activate
    bl request
    mov x21, #0x20000
    mov x22, #0x9a00
    add x21, x21, x22
    ldr w22, mode
    cmp w22, #3
    b.eq until_stop
    cbnz w22, idle
held:
    bl read_pad
    mov w11, #0x201
    movk w11, #0x12, lsl #16
    cmp x4, x11
    b.ne held
    cmp w5, #1
    b.ne bad_pad
    cmp w6, #1
    b.ne bad_pad
    mov x11, #0x7fff00000000
    cmp x7, x11
    b.ne bad_pad
    mov w11, #-32768
    cmp x8, x11
    b.ne bad_pad
released:
    bl read_pad
    cbnz x4, released
    cmp w5, #1
    b.ne bad_pad
    cmp w6, #1
    b.ne bad_pad
    orr x11, x7, x8
    cbnz x11, bad_pad
unplugged:
    bl read_pad
    cbnz w5, unplugged
    cbnz w6, unplugged
    cbnz x4, bad_pad
    b success
until_stop:
    bl read_pad
    tbz x4, #0, bad_pad
    b until_stop
idle:
    and w22, w22, #1
    bl read_pad
    mov x23, x3
idle_sample:
    cbnz x4, bad_pad
    orr x11, x7, x8
    cbnz x11, bad_pad
    cmp w5, w22
    b.ne bad_pad
    cmp w6, w22
    b.ne bad_pad
    sub x11, x3, x23
    cmp x11, #4
    b.hs success
    bl read_pad
    b idle_sample
success:
    svc #7
ipc_error:
    brk #1
map_error:
    brk #2
bad_pad:
    brk #3

read_pad:
    mov x0, #50000
    svc #0xb
    ldar w5, [x21]
    add x9, x21, #0x38
    ldar x9, [x9]
    mov x10, #0x30
    madd x9, x9, x10, x21
    add x9, x9, #0x48
    ldar x10, [x9]
    ldp x3, x4, [x9, #8]
    ldp x7, x8, [x9, #24]
    ldr w6, [x9, #40]
    dmb ishld
    ldr x11, [x9]
    cmp x10, x11
    b.ne read_pad
    cmp x10, x3, lsl #1
    b.ne read_pad
    ret

request:
    ldp x2, x3, [x1]
    stp x2, x3, [x19]
    ldp x2, x3, [x1, #16]
    stp x2, x3, [x19, #16]
    ldp x2, x3, [x1, #32]
    stp x2, x3, [x19, #32]
    ldp x2, x3, [x1, #48]
    stp x2, x3, [x19, #48]
    svc #0x21
    cbnz w0, ipc_error
    ldr w0, [x19, #24]
    cbnz w0, ipc_error
    ret

.org 0x10000
mode:
    .word 0
port:
    .asciz "sm:"
.balign 16
open_hid:
    .word 4, 10, 0, 0, 0x49434653, 0, 1, 0, 0x646968
    .zero 28
create_resource:
    .word 4, 0x8000000a, 1, 0, 0, 0, 0, 0, 0x49434653, 0, 0, 0, 7, 0, 0, 0
copy_memory:
    .word 4, 8, 0, 0, 0x49434653
    .zero 44
activate:
    .word 4, 0x8000000a, 1, 0, 0, 0, 0, 0, 0x49434653, 0, 103, 0, 7, 0, 0, 0
.org 0x30000
