.text
rtld:
    mrs x19, tpidrro_el0
    adr x1, sm
    svc #0x1f
    cbnz w0, fault
    mov w0, w1
    adr x1, open_fs
    bl send
    cbnz w0, fault
    ldr w20, [x19, #12]
    mov w0, w20
    adr x1, set_pid
    bl send
    cbnz w0, fault
    b main
fault:
    brk #1

send:
    ldp x2, x3, [x1]
    stp x2, x3, [x19]
    lsr w4, w2, #20
    ldp x2, x3, [x1, #16]
    stp x2, x3, [x19, #16]
    ldp x2, x3, [x1, #32]
    stp x2, x3, [x19, #32]
    ldp x2, x3, [x1, #48]
    stp x2, x3, [x19, #48]
    cbz w4, exchange
    mov x2, sp
    str w24, [x19, #8]
    str w2, [x19, #12]
    ubfx x3, x2, #32, #4
    lsl w3, w3, #28
    lsr x2, x2, #36
    orr w3, w3, w2, lsl #2
    orr w3, w3, #1
    str w3, [x19, #16]
    stp x25, x24, [x19, #48]
exchange:
    svc #0x21
    cbnz w0, fault
    ldr w2, [x19, #16]
    ldr w3, sfco
    cmp w2, w3
    b.ne fault
    ldr w0, [x19, #24]
    ret

sm:
    .asciz "sm:"
sfco:
    .ascii "SFCO"
open_fs:
    .word 4, 10, 0, 0, 0x49434653, 0, 1, 0
    .asciz "fsp-srv"
    .zero 24
set_pid:
    .word 4, 0x8000000a, 1, 0, 0, 0, 0, 0, 0x49434653, 0, 1, 0
    .zero 16

.org 0x10000
main:
    sub sp, sp, #1024
    mov w0, w20
    adr x1, wrong_program
    bl send
    ldr w22, not_found
    cmp w0, w22
    b.ne fault
    adr x23, current
next_open:
    mov w0, w20
    mov x1, x23
    bl send
    ldr w27, expected_size
    cbnz w27, present
    ldr x27, directory_size
    cbnz x27, present
    cmp w0, w22
    b.ne fault
    b next_command
present:
    cbnz w0, fault
    ldr w21, [x19, #12]
    mov w0, w21
    adr x1, get_size
    bl send
    cbnz w0, fault
    ldr x2, [x19, #32]
    cmp x2, x27
    b.ne fault
    mov w0, w21
    adr x1, resize
    bl send
    ldr w2, denied
    cmp w0, w2
    b.ne fault
    str xzr, [sp]
    ldr w24, expected_size
    adr x26, probes
    cbz w24, probe
    mov x25, #0
    adr x26, expected
    b read_one
probe:
    ldp x25, x24, [x26], #16
read_one:
    bl read
    cbnz w0, fault
    mov x4, #0
compare:
    ldrb w5, [sp, x4]
    ldrb w6, [x26, x4]
    cmp w5, w6
    b.ne fault
    add x4, x4, #1
    cmp x4, x24
    b.ne compare
    ldr w2, expected_size
    cbnz w2, check_write
    add x26, x26, x24
    ldr x2, [x26, #8]
    cbnz x2, probe
check_write:
    mov w0, w21
    adr x1, write_request
    bl send
    ldr w2, denied
    cmp w0, w2
    b.ne fault
    sub x25, x27, x24
    add x25, x25, #1
    bl read
    ldr w2, out_of_range
    cmp w0, w2
    b.ne fault
next_command:
    adr x1, by_program
    cmp x23, x1
    mov x23, x1
    b.ne next_open
    svc #7
    brk #2

read:
    mov w0, w21
    adr x1, read_request
    b send

not_found:
    .word (1002 << 9) | 2
denied:
    .word (6203 << 9) | 2
out_of_range:
    .word (3005 << 9) | 2
current:
    .word 4, 8, 0, 0, 0x49434653, 0, 200, 0
    .zero 32
by_program:
    .word 4, 10, 0, 0, 0x49434653, 0, 201, 0, 0x1234, 1
    .zero 24
wrong_program:
    .word 4, 10, 0, 0, 0x49434653, 0, 201, 0, 0x1235, 1
    .zero 24
get_size:
    .word 4, 8, 0, 0, 0x49434653, 0, 4, 0
    .zero 32
resize:
    .word 4, 10, 0, 0, 0x49434653, 0, 3, 0
    .zero 32
read_request:
    .word 0x01000004, 12, 0, 0, 0, 0, 0, 0, 0x49434653, 0, 0, 0
    .zero 16
write_request:
    .word 0x00100004, 12, 0, 0, 0, 0, 0, 0, 0x49434653, 0, 1, 0
    .zero 16

.org 0x18000
expected_size:
    .word 0
expected:
.org 0x18800
directory_size:
    .quad 0
probes:
.org 0x20000
