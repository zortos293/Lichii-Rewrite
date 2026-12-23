.text
.global _start
_start:
    // QEMU linux-user: read a function address, then write its 64-bit result.
    sub sp, sp, #16
    mov x0, #0
    mov x1, sp
    mov x2, #8
    mov x8, #63
    svc #0
    cmp x0, #8
    b.ne failed
    ldr x9, [sp]
    blr x9
    str x0, [sp]
    mov x0, #1
    mov x1, sp
    mov x2, #8
    mov x8, #64
    svc #0
    cmp x0, #8
    cset x0, ne
    b exit
failed:
    mov x0, #1
exit:
    mov x8, #93
    svc #0

.global probe_flags
probe_flags:
    mov x0, #0x7fffffffffffffff
    adds x0, x0, #1
    mrs x1, nzcv
    adcs x0, x0, x0
    mrs x2, nzcv
    orr x0, x2, x1, lsl #32
    ret

.global probe_simd
probe_simd:
    movi v0.16b, #0x7f
    movi v1.16b, #3
    msr fpsr, xzr
    sqadd v0.16b, v0.16b, v1.16b
    saddlv h0, v0.16b
    umov w0, v0.h[0]
    mrs x1, fpsr
    orr x0, x0, x1, lsl #32
    ret

.arch armv8.4-a+dotprod+fp16+sm4
.global probe_udot
probe_udot:
    movi v0.4s, #7
    movi v1.16b, #0xfd
    movi v2.16b, #5
    udot v0.4s, v1.16b, v2.16b
    fmov x0, d0
    ret

.global probe_fp16
probe_fp16:
    fmov h0, #1.5
    fmul h0, h0, h0
    umov w0, v0.h[0]
    ret

.global probe_flagm
probe_flagm:
    mov x0, #0x80
    cmp x0, x0
    setf8 w0
    cfinv
    mrs x0, nzcv
    ret

.global probe_lse
probe_lse:
    mov x1, #11
    mov x2, #31
    str x1, [sp, #-16]!
    ldaddal x2, x0, [sp]
    ldr x1, [sp], #16
    orr x0, x0, x1, lsl #32
    ret

.global probe_rcpc
probe_rcpc:
    mov x0, #0x8001
    str x0, [sp, #-16]!
    ldapr x0, [sp]
    add sp, sp, #16
    ret

.global probe_stlur
probe_stlur:
    sub sp, sp, #1024
    str xzr, [sp]
    str xzr, [sp, #512]
    add x1, sp, #1
    mov x2, #0x42
    stlur x2, [x1, #-1]
    ldr x0, [sp]
    ldr x1, [sp, #512]
    orr x0, x0, x1, lsl #32
    add sp, sp, #1024
    ret

.global probe_ldapur
probe_ldapur:
    sub sp, sp, #1024
    mov x2, #0xfffe
    str x2, [sp]
    str xzr, [sp, #512]
    add x1, sp, #256
    ldapursh x0, [x1, #-256]
    add sp, sp, #1024
    ret

.global probe_sm4ekey
probe_sm4ekey:
    sm4ekey v0.4s, v1.4s, v2.4s
    ret
