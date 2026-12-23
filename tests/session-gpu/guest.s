.text
    b entry
    .word mod - .text
    .ascii "HOMEBREWNRO0"
    .word 0, 0x40000, 0
    .word 0, 0x10000, 0x10000, 0x10000, 0x20000, 0x20000
.org 0x80
mod:
    .ascii "MOD0"
    .word dynamic - mod
bootstrap:
    brk #1
entry:
    ldr w28, mode
    svc #0x4e56
    cbz x0, fail
    adr x1, other
    mov x2, #0
    adr x3, storage
    mov x4, #44
    mov x5, #1
    svc #8
    cbnz x0, fail
    mov x0, x1
    svc #9
    cbnz x0, fail

    adr x0, resolver
    cmp w28, #3
    csel x0, xzr, x0, eq
    bl bootstrap
    mov x19, x0
    adr x20, builder
    adr x21, device
    adr x22, queue
    adr x23, sync
    adr x24, pool
    adr x25, commands
    adr x26, storage
    adr x1, device_defaults
    bl lookup
    mov x0, x20
    blr x16
    adr x1, device_init
    bl lookup
    mov x0, x21
    mov x1, x20
    blr x16
    cbz x0, fail
    adr x1, queue_device
    bl lookup
    mov x0, x20
    mov x1, x21
    blr x16
    adr x1, queue_defaults
    bl lookup
    mov x0, x20
    blr x16
    adr x1, queue_init
    bl lookup
    mov x0, x22
    mov x1, x20
    blr x16
    cbz x0, fail
    adr x1, sync_init
    bl lookup
    mov x0, x23
    mov x1, x21
    blr x16
    adr x1, wait
    bl lookup
    mov x27, x16
    adr x1, fence
    bl lookup
    mov x0, x22
    mov x1, x23
    mov x2, #0
    mov x3, #0
    blr x16
    mov x0, x23
    mov x1, #-1
    blr x27
    cmp x0, #1
    b.ne fail

    adr x1, pool_defaults
    bl lookup
    mov x0, x20
    blr x16
    adr x1, pool_device
    bl lookup
    mov x0, x20
    mov x1, x21
    blr x16
    adr x1, pool_storage
    bl lookup
    mov x0, x20
    mov x1, x26
    mov x2, #0x10000
    cmp w28, #1
    cinc x1, x1, eq
    sub x3, x2, #1
    csel x2, x3, x2, eq
    blr x16
    adr x1, pool_init
    bl lookup
    mov x0, x24
    mov x1, x20
    blr x16
    cbz x0, fail
    mov x0, x26
    mov x1, #0x10000
    mov x2, #1
    svc #2
    cbz x0, fail
    adr x1, pool_address
    bl lookup
    mov x0, x24
    blr x16
    mov x27, x0
    adr x1, command_init
    bl lookup
    mov x0, x25
    mov x1, x21
    blr x16
    adr x1, begin
    bl lookup
    mov x0, x25
    blr x16
    adr x1, update
    bl lookup
    mov x0, x25
    mov x1, x27
    mov x2, #128
    mov x3, #20
    mov x4, #4
    adr x5, payload
    blr x16
    adr x1, end
    bl lookup
    mov x0, x25
    blr x16
    str x0, [x20]
    adr x1, submit
    bl lookup
    mov x0, x22
    mov x1, #1
    mov x2, x20
    blr x16
    adr x1, finish
    bl lookup
    mov x0, x22
    blr x16
    ldr w1, [x26, #20]
    ldr w2, payload
    cmp w1, w2
    b.ne fail
    cmp w28, #2
    b.ne release
    svc #0x4e57
loop:
    adr x1, finish
    bl lookup
    mov x0, x22
    blr x16
    b loop
release:
    adr x1, pool_close
    bl lookup
    mov x0, x24
    blr x16
    mov x0, x26
    mov x1, #0x10000
    mov x2, #1
    svc #2
    cbnz x0, fail
    adr x1, progress
    mov w0, #1
    stlr w0, [x1]
check:
    ldar w0, [x1]
    cmp w0, #2
    b.ne check
    svc #7
fail:
    brk #2
lookup:
    mov x17, x30
    mov x0, #0
    blr x19
    mov x16, x0
    ret x17
other:
    mov x19, #0
repeat:
    mov x0, #0
    svc #0x21
    cbz x0, fail
    and x1, x19, #1
    lsl x1, x1, #21
    svc #1
    cbnz x0, fail
    add x19, x19, #1
    adr x1, progress
    ldar w0, [x1]
    cbz w0, repeat
    mov w0, #2
    stlr w0, [x1]
    svc #0xa

.org 0x10000
hash: .word 1, 2, 1, 0, 0
.balign 8
symbols:
    .zero 24
    .word 1, 0x10012
    .quad bootstrap - .text, 4
strings: .asciz "\0nvnBootstrapLoader"
resolver: .asciz "nvnDeviceGetProcAddress"
device_defaults: .asciz "nvnDeviceBuilderSetDefaults"
device_init: .asciz "nvnDeviceInitialize"
queue_device: .asciz "nvnQueueBuilderSetDevice"
queue_defaults: .asciz "nvnQueueBuilderSetDefaults"
queue_init: .asciz "nvnQueueInitialize"
sync_init: .asciz "nvnSyncInitialize"
fence: .asciz "nvnQueueFenceSync"
wait: .asciz "nvnSyncWait"
pool_defaults: .asciz "nvnMemoryPoolBuilderSetDefaults"
pool_device: .asciz "nvnMemoryPoolBuilderSetDevice"
pool_storage: .asciz "nvnMemoryPoolBuilderSetStorage"
pool_init: .asciz "nvnMemoryPoolInitialize"
pool_address: .asciz "nvnMemoryPoolGetBufferAddress"
command_init: .asciz "nvnCommandBufferInitialize"
begin: .asciz "nvnCommandBufferBeginRecording"
update: .asciz "nvnCommandBufferUpdateUniformBuffer"
end: .asciz "nvnCommandBufferEndRecording"
submit: .asciz "nvnQueueSubmitCommands"
finish: .asciz "nvnQueueFinish"
pool_close: .asciz "nvnMemoryPoolFinalize"
.balign 4
payload: .word 0x6543abcd
.org 0x1fffc
mode: .word 0
.org 0x20000
dynamic:
    .quad 4, hash - .text, 5, strings - .text, 6, symbols - .text
    .quad 10, resolver - strings, 11, 24, 0, 0
progress: .word 0
.balign 8
builder: .zero 256
device: .zero 256
queue: .zero 256
sync: .zero 256
pool: .zero 256
commands: .zero 256
.org 0x30000
storage: .zero 0x10000
