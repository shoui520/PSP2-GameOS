/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * sdif_cave.S - Position-independent Thumb-2 Enso-safe MBR block 0 -> block 1
 * redirect cave for 3.65-CEX os0:kd/sdif.elf (appended at seg0+0xbce0).
 *
 * Copyright (C) 2026 shoui520
 *
 * Hooks sceMmcReadSector (0x81003e7c):
 *   r0 = SdifMmcContext *part
 *   r1 = unsigned int sector
 *   r2 = void *buffer
 *   r3 = unsigned int count
 *
 * When part->contextGlobal->port.index == 0 (eMMC) and sector == 0:
 *  - count == 1: read sector 1 into caller's buffer; keep if it starts with
 *    "Sony Computer En" (Enso MBR), otherwise fall back to sector 0.
 *  - count >= 2: read sectors 0..count-1; if buffer+0x200 starts with
 *    "Sony Computer En", copy 512 bytes from buffer+0x200 to buffer.
 */

    .syntax unified
    .arch armv7-a
    .thumb
    .section .text.cave, "ax", %progbits

    .global _cave_start
_cave_start:
    /* Quick bypass if sector != 0 or part == NULL or buffer == NULL or count == 0 */
    cmp     r1, #0
    bne     .Lorig_entry
    cmp     r0, #0
    beq     .Lorig_entry
    cmp     r2, #0
    beq     .Lorig_entry
    cmp     r3, #0
    beq     .Lorig_entry

    /* Check part->contextGlobal->port.index == 0 (offset 0x2420 in SdifContextGlobal) */
    ldr     r12, [r0, #0]           /* contextGlobal */
    cmp     r12, #0
    beq     .Lorig_entry
    add.w   r12, r12, #0x2400
    ldr.w   r12, [r12, #0x20]       /* port.index */
    cmp     r12, #0
    bne     .Lorig_entry

    /* eMMC sector 0 read (even register push preserves 8-byte EABI stack alignment) */
    push    {r4, r5, r6, r7, r8, lr}
    mov     r4, r0                  /* part */
    mov     r5, r2                  /* buf */
    mov     r6, r3                  /* count */

    cmp     r6, #1
    bne     .Lmulti_sector

    /* count == 1: read sector 1 directly into caller's DMA-aligned buf */
    movs    r1, #1
    bl      .Lcall_orig
    cmp     r0, #0
    blt     .Lret
    mov     r7, r0                  /* save ret */
    mov     r0, r5
    bl      .Lis_sce_mbr
    cbnz    r0, .Lret_saved         /* Enso MBR found; keep sector 1 */

    /* Non-Enso console -> read sector 0 */
    mov     r0, r4
    movs    r1, #0
    mov     r2, r5
    movs    r3, #1
    bl      .Lcall_orig
    b       .Lret

.Lmulti_sector:
    /* count >= 2: read sectors 0..count-1 normally */
    movs    r1, #0
    bl      .Lcall_orig
    cmp     r0, #0
    blt     .Lret
    mov     r7, r0
    add.w   r0, r5, #0x200
    bl      .Lis_sce_mbr
    cbz     r0, .Lret_saved

    /* Copy sector 1 (buf + 0x200) -> sector 0 (buf), 512 bytes */
    mov     r0, r5
    add.w   r1, r5, #0x200
    mov.w   r2, #0x200
.Lcopy512:
    ldr     r3, [r1], #4
    str     r3, [r0], #4
    subs    r2, #4
    bne     .Lcopy512

.Lret_saved:
    mov     r0, r7
.Lret:
    pop     {r4, r5, r6, r7, r8, pc}

/* Check if r0 starts with "Sony Computer En" -> returns 1 or 0 */
.Lis_sce_mbr:
    ldr     r1, [r0, #0]
    ldr     r2, .Lmbr_w0
    cmp     r1, r2
    bne     .Lmbr_no
    ldr     r1, [r0, #4]
    ldr     r2, .Lmbr_w1
    cmp     r1, r2
    bne     .Lmbr_no
    ldr     r1, [r0, #8]
    ldr     r2, .Lmbr_w2
    cmp     r1, r2
    bne     .Lmbr_no
    ldr     r1, [r0, #12]
    ldr     r2, .Lmbr_w3
    cmp     r1, r2
    bne     .Lmbr_no
    movs    r0, #1
    bx      lr
.Lmbr_no:
    movs    r0, #0
    bx      lr

/* Replay displaced instructions of sceMmcReadSector (0x81003e7c..0x81003e85) */
.Lcall_orig:
.Lorig_entry:
    cmp     r2, #0
    it      ne
    cmpne   r0, #0
    stmdb   sp!, {r4, r5, r6, r7, r8, r9, sl, fp, lr}
    b.w     sdif_orig_cont

    .balign 4
.Lmbr_w0:   .word 0x796E6F53        /* "Sony" */
.Lmbr_w1:   .word 0x6D6F4320        /* " Com" */
.Lmbr_w2:   .word 0x65747570        /* "pute" */
.Lmbr_w3:   .word 0x6E452072        /* "r En" */
