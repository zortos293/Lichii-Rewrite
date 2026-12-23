.section .rtld,"ax"
.global Start
Start:
    cbnz x0, fault
    cbz w1, fault
    adr x2, slot
    ldr x3, [x2]
    cbnz x3, fault
    adr x3, bootstrap
    str x3, [x2]
    b main
fault:
    brk #1

.section .main,"ax"
main:
    bl Upload
    svc #7
    brk #2

.section .state,"aw"
.global slot, expected
slot: .quad 0
expected: .word 0

.section .provider,"ax"
    brk #3
bootstrap:
    brk #4
