// Litmus threads as guest code. The same bytes run natively and through the recompiler.
// args (x0): base, n, sync, me, nthreads, pre, seed, out, epoch
// instance: x +0, y +128, z +256, w +384, stride 512. w12 = 1, results w6 and w7
        .arch armv8.2-a+lse+rcpc
        .text
        .macro BEGIN name
        .globl \name
        .type \name, %function
        .balign 64
\name:  mov x8, x0
        ldp x1, x0, [x8, #0]
        ldp x13, x14, [x8, #16]
        ldp x15, x16, [x8, #32]
        ldr x17, [x8, #48]
        ldr x5, [x8, #64]
        ldr x8, [x8, #56]
        add x0, x5, x0
        add x14, x13, x14, lsl #7
100:    add x2, x1, #128
        add x3, x1, #256
        add x4, x1, #384
        tbz x16, #0, 101f
        ldr w9, [x1]
101:    tbz x16, #1, 102f
        ldr w9, [x2]
102:    tbz x16, #2, 103f
        str wzr, [x1]
103:    tbz x16, #3, 104f
        str wzr, [x2]
104:    dmb ish
        add x5, x5, #1
        str x5, [x14]
        mov x9, #0
105:    add x10, x13, x9, lsl #7
106:    ldr x11, [x10]
        cmp x11, x5
        b.lo 106b
        add x9, x9, #1
        cmp x9, x15
        b.lo 105b
        eor x17, x17, x17, lsl #13
        eor x17, x17, x17, lsr #7
        eor x17, x17, x17, lsl #17
        and x9, x17, x16, lsr #8
        dmb ish
        cbz x9, 108f
107:    subs x9, x9, #1
        b.ne 107b
108:    mov w12, #1
        mov w6, #0
        mov w7, #0
        .endm
        .macro END name
        stp w6, w7, [x8], #8
        add x1, x1, #512
        cmp x5, x0
        b.lo 100b
        ret
        .size \name, . - \name
        .endm
        // whole tests of the shape "own location then other location", P1 with x and y swapped
        .macro SWAPXY
        mov x9, x1
        mov x10, x2
        .endm

        // ---- store buffering: store own, load other. P0 owns x (z private), P1 owns y (w private)
        .macro SB name, mid:vararg
        BEGIN sb_\name\()_0
        SBBODY_\name x1, x2, x3
        END sb_\name\()_0
        BEGIN sb_\name\()_1
        SBBODY_\name x2, x1, x4
        END sb_\name\()_1
        .endm
        .macro SBBODY_plain a, b, p
        str w12, [\a]
        ldr w6, [\b]
        .endm
        .macro SBBODY_dmb a, b, p
        str w12, [\a]
        dmb ish
        ldr w6, [\b]
        .endm
        .macro SBBODY_dsb a, b, p
        str w12, [\a]
        dsb ish
        ldr w6, [\b]
        .endm
        .macro SBBODY_stlr_ldar a, b, p
        stlr w12, [\a]
        ldar w6, [\b]
        .endm
        .macro SBBODY_stlr_ldapr a, b, p
        stlr w12, [\a]
        ldapr w6, [\b]
        .endm
        .macro SBBODY_swpalmid a, b, p
        str w12, [\a]
        swpal w12, w9, [\p]
        ldr w6, [\b]
        .endm
        .macro SBBODY_ldaddalmid a, b, p
        str w12, [\a]
        ldaddal w12, w9, [\p]
        ldr w6, [\b]
        .endm
        .macro SBBODY_casalmid a, b, p
        str w12, [\a]
        mov w9, #0
        casal w9, w12, [\p]
        ldr w6, [\b]
        .endm
        .macro SBBODY_llscmid a, b, p
        str w12, [\a]
1:      ldaxr w9, [\p]
        stlxr w10, w12, [\p]
        cbnz w10, 1b
        ldr w6, [\b]
        .endm
        .macro SBBODY_swpl_ldar a, b, p
        swpl w12, w9, [\a]
        ldar w6, [\b]
        .endm
        .macro SBBODY_swpal_ldar a, b, p
        swpal w12, w9, [\a]
        ldar w6, [\b]
        .endm
        .macro SBBODY_ldaddal_ldar a, b, p
        ldaddal w12, w9, [\a]
        ldar w6, [\b]
        .endm
        .macro SBBODY_casal_ldar a, b, p
        mov w9, #0
        casal w9, w12, [\a]
        ldar w6, [\b]
        .endm
        .macro SBBODY_stlxr_ldar a, b, p
1:      ldxr w9, [\a]
        stlxr w10, w12, [\a]
        cbnz w10, 1b
        ldar w6, [\b]
        .endm
        .macro SBBODY_llsc_ldar a, b, p
1:      ldaxr w9, [\a]
        stlxr w10, w12, [\a]
        cbnz w10, 1b
        ldar w6, [\b]
        .endm
        // What the unpatched back end emitted for the two above: allowed by the architecture.
        .macro SBBODY_asemitted_ldar a, b, p
1:      ldaxr w9, [\a]
        stlxr w10, w12, [\a]
        cbnz w10, 1b
        ldr w6, [\b]
        dmb ishld
        .endm
        SB plain
        SB dmb
        SB dsb
        SB stlr_ldar
        SB stlr_ldapr
        SB swpalmid
        SB ldaddalmid
        SB casalmid
        SB llscmid
        SB swpl_ldar
        SB swpal_ldar
        SB ldaddal_ldar
        SB casal_ldar
        SB stlxr_ldar
        SB llsc_ldar
        SB asemitted_ldar

        // ---- message passing: writers (x then y) and readers (y into w6, then x into w7)
        .macro W name, a:vararg
        BEGIN mpw_\name
        MPW_\name
        END mpw_\name
        .endm
        .macro MPW_plain
        str w12, [x1]
        str w12, [x2]
        .endm
        .macro MPW_dmb
        str w12, [x1]
        dmb ish
        str w12, [x2]
        .endm
        .macro MPW_dmbst
        str w12, [x1]
        dmb ishst
        str w12, [x2]
        .endm
        .macro MPW_stlr
        str w12, [x1]
        stlr w12, [x2]
        .endm
        .macro MPW_swpl
        str w12, [x1]
        swpl w12, w9, [x2]
        .endm
        .macro MPW_ldaddl
        str w12, [x1]
        ldaddl w12, w9, [x2]
        .endm
        .macro MPW_casl
        str w12, [x1]
        mov w9, #0
        casl w9, w12, [x2]
        .endm
        .macro MPW_stlxr
        str w12, [x1]
1:      ldxr w9, [x2]
        stlxr w10, w12, [x2]
        cbnz w10, 1b
        .endm
        .macro MPW_swpalmid
        str w12, [x1]
        swpal w12, w9, [x3]
        str w12, [x2]
        .endm
        W plain
        W dmb
        W dmbst
        W stlr
        W swpl
        W ldaddl
        W casl
        W stlxr
        W swpalmid
        .macro R name
        BEGIN mpr_\name
        MPR_\name
        END mpr_\name
        .endm
        .macro MPR_plain
        ldr w6, [x2]
        ldr w7, [x1]
        .endm
        .macro MPR_dmb
        ldr w6, [x2]
        dmb ish
        ldr w7, [x1]
        .endm
        .macro MPR_dmbld
        ldr w6, [x2]
        dmb ishld
        ldr w7, [x1]
        .endm
        .macro MPR_ldar
        ldar w6, [x2]
        ldr w7, [x1]
        .endm
        .macro MPR_ldapr
        ldapr w6, [x2]
        ldr w7, [x1]
        .endm
        .macro MPR_ldaxr
        ldaxr w6, [x2]
        ldr w7, [x1]
        clrex
        .endm
        .macro MPR_ldadda
        ldadda wzr, w6, [x2]
        ldr w7, [x1]
        .endm
        .macro MPR_casa
        mov w6, #5
        casa w6, w6, [x2]
        ldr w7, [x1]
        .endm
        .macro MPR_swpalmid
        ldr w6, [x2]
        swpal w12, w9, [x4]
        ldr w7, [x1]
        .endm
        .macro MPR_addr_eor
        ldr w6, [x2]
        eor w9, w6, w6
        ldr w7, [x1, w9, uxtw]
        .endm
        .macro MPR_addr_sub
        ldr w6, [x2]
        sub x9, x6, x6
        ldr w7, [x1, x9]
        .endm
        .macro MPR_addr_and
        ldr w6, [x2]
        and w9, w6, #0x100
        ldr w7, [x1, w9, uxtw]
        .endm
        .macro MPR_ctrl
        ldr w6, [x2]
        cbz w6, 1f
1:      ldr w7, [x1]
        .endm
        .macro MPR_ctrlisb
        ldr w6, [x2]
        cbz w6, 1f
1:      isb
        ldr w7, [x1]
        .endm
        R plain
        R dmb
        R dmbld
        R ldar
        R ldapr
        R ldaxr
        R ldadda
        R casa
        R swpalmid
        R addr_eor
        R addr_sub
        R addr_and
        R ctrl
        R ctrlisb

        // ---- coherence: one location, read twice
        BEGIN co_w
        str w12, [x1]
        END co_w
        BEGIN co_rr
        ldr w6, [x1]
        ldr w7, [x1]
        END co_rr

        // ---- load buffering: load own, store other
        .macro LB name
        BEGIN lb_\name\()_0
        LBBODY_\name x1, x2
        END lb_\name\()_0
        BEGIN lb_\name\()_1
        LBBODY_\name x2, x1
        END lb_\name\()_1
        .endm
        .macro LBBODY_plain a, b
        ldr w6, [\a]
        str w12, [\b]
        .endm
        .macro LBBODY_dmb a, b
        ldr w6, [\a]
        dmb ish
        str w12, [\b]
        .endm
        .macro LBBODY_data a, b
        ldr w6, [\a]
        eor w9, w6, w6
        add w9, w9, #1
        str w9, [\b]
        .endm
        .macro LBBODY_ctrl a, b
        ldr w6, [\a]
        cbz w6, 1f
1:      str w12, [\b]
        .endm
        .macro LBBODY_ldar a, b
        ldar w6, [\a]
        str w12, [\b]
        .endm
        .macro LBBODY_stlr a, b
        ldr w6, [\a]
        stlr w12, [\b]
        .endm
        .macro LBBODY_swpl a, b
        ldr w6, [\a]
        swpl w12, w9, [\b]
        .endm
        LB plain
        LB dmb
        LB data
        LB ctrl
        LB ldar
        LB stlr
        LB swpl

        // ---- IRIW: writers of x and of y, readers in the two orders. WRC: reader-writer in the middle
        .macro WR name, reg, ins:vararg
        BEGIN \name
        \ins
        END \name
        .endm
        WR iw_x, x1, str w12, [x1]
        WR iw_y, x2, str w12, [x2]
        WR iw_xl, x1, stlr w12, [x1]
        WR iw_yl, x2, stlr w12, [x2]
        .macro IR name
        BEGIN ir_\name\()_0
        IRB_\name x1, x2
        END ir_\name\()_0
        BEGIN ir_\name\()_1
        IRB_\name x2, x1
        END ir_\name\()_1
        .endm
        .macro IRB_plain a, b
        ldr w6, [\a]
        ldr w7, [\b]
        .endm
        .macro IRB_dmb a, b
        ldr w6, [\a]
        dmb ish
        ldr w7, [\b]
        .endm
        .macro IRB_ldar a, b
        ldar w6, [\a]
        ldar w7, [\b]
        .endm
        .macro IRB_addr a, b
        ldr w6, [\a]
        eor w9, w6, w6
        ldr w7, [\b, w9, uxtw]
        .endm
        IR plain
        IR dmb
        IR ldar
        IR addr
        BEGIN wrc_mid
        ldr w6, [x1]
        dmb ish
        str w6, [x2]
        END wrc_mid
        BEGIN wrc_midl
        ldr w6, [x1]
        stlr w6, [x2]
        END wrc_midl

        // ---- A-B-A: a store-exclusive after another thread changed the value and put it back. w6 = status, w7 = handshakes
        BEGIN aba_0
        ldxr w9, [x1]
        str w12, [x2]
1:      ldr w10, [x3]
        cbz w10, 1b
        dmb ish
        stxr w6, w12, [x1]
        END aba_0
        BEGIN aba_1
1:      ldr w10, [x2]
        cbz w10, 1b
        dmb ish
        mov w9, #7
        str w9, [x1]
        dmb ish
        str wzr, [x1]
        dmb ish
        str w12, [x3]
        END aba_1
        // Contended counters. x0 = address, x1 = iterations, x2 = 1.
        .macro COUNTER name
        .globl \name
        .type \name, %function
\name:  mov x2, #1
1:
        .endm
        .macro NEXT
        subs x1, x1, #1
        b.ne 1b
        ret
        .endm
        .macro EXCLUSIVE name, load, store, value
        COUNTER \name
        \load \value, [x0]
        add \value, \value, #1
        \store w4, \value, [x0]
        cbnz w4, 1b
        NEXT
        .endm
        EXCLUSIVE llsc8, ldxrb, stxrb, w3
        EXCLUSIVE llsc16, ldxrh, stxrh, w3
        EXCLUSIVE llsc32, ldxr, stxr, w3
        EXCLUSIVE llsc32al, ldaxr, stlxr, w3
        EXCLUSIVE llsc64, ldxr, stxr, x3
        COUNTER llscp
        ldxp x4, x5, [x0]
        add x4, x4, #1
        add x5, x5, #3
        stxp w6, x4, x5, [x0]
        cbnz w6, 1b
        NEXT
        COUNTER add_plain
        ldadd w2, w3, [x0]
        NEXT
        COUNTER add_ordered
        ldaddal w2, w3, [x0]
        NEXT
        COUNTER compare
        ldr w3, [x0]
        add w4, w3, #1
        mov w5, w3
        cas w3, w4, [x0]
        cmp w3, w5
        b.ne 1b
        NEXT
        COUNTER compare_pair
        ldp x4, x5, [x0]
        add x6, x4, #1
        add x7, x5, #3
        mov x8, x4
        mov x9, x5
        caspal x4, x5, x6, x7, [x0]
        cmp x4, x8
        ccmp x5, x9, #0, eq
        b.ne 1b
        NEXT
        .macro LOCK name, lse
        COUNTER \name
        .if \lse
        swpa w2, w3, [x0]
        cbnz w3, 1b
        .else
        ldaxr w3, [x0]
        cbnz w3, 1b
        stxr w4, w2, [x0]
        cbnz w4, 1b
        .endif
        ldr w3, [x0, #128]
        add w3, w3, #1
        str w3, [x0, #128]
        stlr wzr, [x0]
        NEXT
        .endm
        LOCK lock_llsc, 0
        LOCK lock_lse, 1

        // Sequentially consistent exchange and load as the entry test for a critical section.
        .macro DEKKER name, lse
        .globl \name
        .type \name, %function
\name:  mov x4, #0
        mov w5, #1
1:      .if \lse
        swpal w5, w6, [x0]
        .else
        ldaxr w6, [x0]
        stlxr w7, w5, [x0]
        cbnz w7, 1b
        .endif
        ldar w6, [x1]
        cbnz w6, 2f
        ldr w6, [x2]
        add w6, w6, #1
        str w6, [x2]
        add x4, x4, #1
2:      stlr wzr, [x0]
        subs x3, x3, #1
        b.ne 1b
        mov x0, x4
        ret
        .endm
        DEKKER dekker_llsc, 0
        DEKKER dekker_lse, 1
        .section .note.GNU-stack,"",%progbits
