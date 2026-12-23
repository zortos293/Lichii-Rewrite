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
    cmp w28, #7
    b.hs setup
    adr x1, other
    mov x2, #0
    adr x3, storage
    mov x4, #44
    mov x5, #1
    cmp w28, #5
    csel x5, xzr, x5, hs
    svc #8
    cbnz x0, fail
    mov x0, x1
    svc #9
    cbnz x0, fail

setup:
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
    cmp w28, #7
    b.eq sampler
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
    cmp w28, #8
    b.hs install_refill
    cmp w28, #4
    b.hs events
record:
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
    mov x15, #19
    blr x16
    cmp w28, #8
    b.lo close
    cmp x0, x25
    b.ne fail
    cmp x15, #19
    b.ne fail
    adr x1, command_used
    bl lookup
    mov x0, x25
    blr x16
    cmp x0, #40
    b.ne fail
close:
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
    cmp w28, #8
    b.hs check_refills
    cmp w28, #2
    b.ne release
    svc #0x4e57
loop:
    adr x1, finish
    bl lookup
    mov x0, x22
    blr x16
    b loop
install_refill:
    adr x1, add_command
    bl lookup
    mov x0, x25
    mov x1, x24
    mov x2, #4096
    mov x3, #32
    blr x16
    adr x1, add_control
    bl lookup
    mov x0, x25
    adr x1, control
    mov x2, #48
    blr x16
    adr x1, set_callback
    bl lookup
    mov x0, x25
    adr x1, grow
    blr x16
    adr x1, set_data
    bl lookup
    mov x0, x25
    adr x1, refills
    blr x16
    adr x1, get_callback
    bl lookup
    mov x0, x25
    blr x16
    adr x1, grow
    cmp x0, x1
    b.ne fail
    adr x1, get_data
    bl lookup
    mov x0, x25
    blr x16
    adr x1, refills
    cmp x0, x1
    b.ne fail
    b record
grow:
    cmp x0, x25
    b.ne fail
    adr x4, refills
    cmp x3, x4
    b.ne fail
    ldr w4, [x3]
    cmp x1, x4
    b.ne fail
    add w4, w4, #1
    str w4, [x3]
    cmp w28, #9
    b.eq no_memory
    stp x29, x30, [sp, #-16]!
    cbnz x1, more_control
    cmp x2, #512
    b.ne fail
    adr x1, add_command
    bl lookup
    mov x0, x25
    mov x1, x24
    mov x2, #8192
    mov x3, #512
    b add
more_control:
    cmp x2, #256
    b.ne fail
    adr x1, add_control
    bl lookup
    mov x0, x25
    adr x1, control
    add x1, x1, #48
    mov x2, #256
add:
    blr x16
    ldp x29, x30, [sp], #16
    mov x0, #0
    mov x15, #0
no_memory:
    ret
check_refills:
    ldr w0, refills
    cmp w0, #2
    b.ne fail
    svc #7
events:
    adr x1, event_defaults
    bl lookup
    mov x0, x20
    blr x16
    adr x1, event_storage
    bl lookup
    mov x0, x20
    mov x1, x24
    mov x2, #4092
    blr x16
    adr x1, event_init
    bl lookup
    adr x0, event
    mov x1, x20
    blr x16
    cbz x0, fail
    adr x1, begin
    bl lookup
    mov x0, x25
    blr x16
    adr x1, wait_event
    bl lookup
    mov x0, x25
    adr x1, event
    mov x2, #0
    mov x3, #9
    blr x16
    adr x1, signal_event
    bl lookup
    mov x0, x25
    adr x1, event
    mov x2, #1
    mov x3, #2
    mov x4, #0
    mov x5, #3
    blr x16
    adr x1, copy_buffer
    bl lookup
    mov x0, x25
    add x1, x27, #4092
    mov x2, x27
    mov x3, #4
    mov x4, #0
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
    adr x1, fence
    bl lookup
    mov x0, x22
    mov x1, x23
    mov x2, #0
    mov x3, #0
    blr x16
    adr x1, signal
    bl lookup
    mov x27, x16
    adr x1, wait
    bl lookup
    mov x0, x23
    cmp w28, #4
    b.ne park
    svc #0x1e
    mov x24, x0
    mov x0, x23
    mov x1, #0xf080
    movk x1, #0x2fa, lsl #16
    blr x16
    cmp x0, #2
    b.ne fail
    svc #0x1e
    sub x0, x0, x24
    mov x1, #0xa600
    movk x1, #0xe, lsl #16
    cmp x0, x1
    b.lo fail
    ldr w1, [x26, #4092]
    cbnz w1, fail
    ldr w1, [x26]
    cbnz w1, fail
    adr x0, event
    mov x1, #0
    mov x2, #9
    blr x27
    adr x1, wait
    bl lookup
    mov x0, x23
    b await
park:
    adr x1, producer
    stlr x27, [x1]
await:
    mov x1, #-1
    blr x16
    cmp x0, #1
    b.hi fail
    ldr w1, [x26, #4092]
    cmp w1, #12
    b.ne fail
    ldr w1, [x26]
    cmp w1, #12
    b.ne fail
    svc #7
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
sampler:
    adr x1, sampler_device
    bl lookup
    mov x0, x20
    mov x1, x21
    blr x16
    adr x1, sampler_defaults
    bl lookup
    mov x0, x20
    blr x16
    adr x1, sampler_set_bias
    bl lookup
    mov x0, x20
    fmov s0, #-0.75
    blr x16
    adr x1, sampler_get_bias
    bl lookup
    mov x0, x20
    movi v0.16b, #0xa5
    blr x16
    cmp x0, x20
    b.ne fail
    fmov s1, #-0.75
    fcmp s0, s1
    b.ne fail
    movi v1.16b, #0xa5
    ins v1.s[0], v0.s[0]
    eor v1.16b, v1.16b, v0.16b
    umaxv b1, v1.16b
    umov w1, v1.b[0]
    cbnz w1, fail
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
    ldr w28, mode
    cmp w28, #5
    b.hs produce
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
produce:
    mov x0, #1
    lsl x0, x0, #20
    svc #0xb
    adr x1, producer
    ldar x16, [x1]
    cbz x16, produce
    cmp w28, #6
    b.ne signal_cpu
    svc #0x4e58
    svc #0xa
signal_cpu:
    adr x0, event
    mov x1, #0
    mov x2, #9
    blr x16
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
sampler_device: .asciz "nvnSamplerBuilderSetDevice"
sampler_defaults: .asciz "nvnSamplerBuilderSetDefaults"
sampler_set_bias: .asciz "nvnSamplerBuilderSetLodBias"
sampler_get_bias: .asciz "nvnSamplerBuilderGetLodBias"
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
add_command: .asciz "nvnCommandBufferAddCommandMemory"
add_control: .asciz "nvnCommandBufferAddControlMemory"
set_callback: .asciz "nvnCommandBufferSetMemoryCallback"
set_data: .asciz "nvnCommandBufferSetMemoryCallbackData"
get_callback: .asciz "nvnCommandBufferGetMemoryCallback"
get_data: .asciz "nvnCommandBufferGetMemoryCallbackData"
command_used: .asciz "nvnCommandBufferGetCommandMemoryUsed"
begin: .asciz "nvnCommandBufferBeginRecording"
update: .asciz "nvnCommandBufferUpdateUniformBuffer"
end: .asciz "nvnCommandBufferEndRecording"
submit: .asciz "nvnQueueSubmitCommands"
finish: .asciz "nvnQueueFinish"
pool_close: .asciz "nvnMemoryPoolFinalize"
event_defaults: .asciz "nvnEventBuilderSetDefaults"
event_storage: .asciz "nvnEventBuilderSetStorage"
event_init: .asciz "nvnEventInitialize"
signal: .asciz "nvnEventSignal"
wait_event: .asciz "nvnCommandBufferWaitEvent"
signal_event: .asciz "nvnCommandBufferSignalEvent"
copy_buffer: .asciz "nvnCommandBufferCopyBufferToBuffer"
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
event: .zero 64
producer: .quad 0
refills: .quad 0
control: .zero 304
.org 0x30000
storage: .zero 0x10000
