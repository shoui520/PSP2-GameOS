/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * ARMv7 4-core warm-reset resume trampoline.
 *
 * Copyright (C) 2026 shoui520
 *
 * Entered on all 4 cores from SKBL's compatSramResume at VA == PA == B
 * (1 MiB aligned PhyCont buffer) in ARM Supervisor mode with IRQs masked
 * and our 1:1 non-cacheable L1 page table active in TTBR0.
 *
 * Each core disables the MMU/caches and signals arrived[cpu]. Core 0 waits
 * for cores 1..3, copies SceKblParam (0x40200100), nsbl.bin (0x51000000),
 * and the boot bundle (0x51200000), flushes I-cache, and releases cores 1..3
 * to enter NSKBL at 0x51000000.
 */

    .syntax unified
    .arm
    .section .text.start, "ax", %progbits
    .global _start

#define OFF_TRAMP_HDR   0x08200
#define OFF_KBL_PARAM   0x08400
#define OFF_NSBL        0x10000
#define OFF_BUNDLE      0x40000

#define PA_KBL_PARAM    0x40200100
#define PA_NSBL         0x51000000

_start:
    cpsid   aif, #0x13              /* Supervisor mode, IRQ/FIQ/Abt masked */
    clrex

    /* Staging base B = PA of _start */
    adr     r5, _start

    /* Disable MMU, caches, and branch prediction */
    mov     r0, #0
    mcr     p15, 0, r0, c1, c0, 0   /* SCTLR = 0 */
    dsb     sy
    isb     sy

    mcr     p15, 0, r0, c7, c5, 0   /* ICIALLU */
    mcr     p15, 0, r0, c7, c5, 6   /* BPIALL */
    mcr     p15, 0, r0, c8, c7, 0   /* TLBIALL */
    dsb     sy
    isb     sy

    /* r4 = CPU ID (0..3) */
    mrc     p15, 0, r4, c0, c0, 5   /* MPIDR */
    and     r4, r4, #3

    /* r6 = &TrampolineHeader (B + 0x08200) */
    add     r6, r5, #OFF_TRAMP_HDR

    /* Signal arrived[cpu] = 1 */
    add     r1, r6, #0x10           /* &arrived[0] */
    mov     r0, #1
    str     r0, [r1, r4, lsl #2]
    dsb     sy
    sev

    cmp     r4, #0
    bne     secondary_wait

    /* Core 0: wait for cores 1..3 */
wait_cores:
    ldr     r0, [r1, #4]
    ldr     r2, [r1, #8]
    ldr     r3, [r1, #12]
    and     r0, r0, r2
    and     r0, r0, r3
    cmp     r0, #0
    wfeeq
    beq     wait_cores

    /* Copy SceKblParam (0x200 bytes) -> 0x40200100 */
    ldr     r0, =PA_KBL_PARAM
    add     r1, r5, #OFF_KBL_PARAM
    mov     r2, #0x200
    bl      copy_words

    /* Copy NSKBL -> 0x51000000 */
    ldr     r0, =PA_NSBL
    add     r1, r5, #OFF_NSBL
    ldr     r2, [r6, #0x00]         /* nsbl_size */
    bl      copy_words

    /* Copy boot bundle -> bundle_dst */
    ldr     r2, [r6, #0x04]         /* bundle_size */
    cmp     r2, #0
    beq     done_copy
    ldr     r0, [r6, #0x08]         /* bundle_dst (0x51200000) */
    add     r1, r5, #OFF_BUNDLE
    bl      copy_words

done_copy:
    dsb     sy
    mov     r0, #0
    mcr     p15, 0, r0, c7, c5, 0   /* ICIALLU */
    mcr     p15, 0, r0, c7, c5, 6   /* BPIALL */
    dsb     sy
    isb     sy

    /* Release cores 1..3 */
    mov     r0, #1
    str     r0, [r6, #0x0C]         /* go_flag = 1 */
    dsb     sy
    sev
    b       jump_nsbl

secondary_wait:
    ldr     r0, [r6, #0x0C]         /* go_flag */
    cmp     r0, #0
    wfeeq
    beq     secondary_wait

    dsb     sy
    mov     r0, #0
    mcr     p15, 0, r0, c7, c5, 0   /* ICIALLU */
    mcr     p15, 0, r0, c7, c5, 6   /* BPIALL */
    dsb     sy
    isb     sy

jump_nsbl:
    ldr     r0, =PA_NSBL
    bx      r0

/* copy_words(r0=dst, r1=src, r2=len): rounds len up to 4 bytes */
copy_words:
    add     r2, r2, #3
    bic     r2, r2, #3
    cmp     r2, #0
    bxeq    lr
1:
    ldr     r3, [r1], #4
    str     r3, [r0], #4
    subs    r2, r2, #4
    bne     1b
    bx      lr

    .ltorg
