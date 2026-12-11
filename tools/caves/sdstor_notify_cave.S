/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * sdstor_notify_cave.S - Thumb-2 ux0: VFS device-ready notification cave for
 * 3.60/3.65-CEX os0:kd/sdstor.elf (appended at seg0+0x6d40).
 *
 * Copyright (C) 2026 shoui520
 *
 * Called from sdintr_resume_usd (0x810041e2, replacing cmp r4, r0; beq.n ...).
 * On entry:
 *   r4 = interrupt->port (1 for SD2Vita GameCard microSD, 4 for internal uSD)
 *   r0 = sdpart_get_mc_port()
 *   r9 = sdintr_resume_usd status (0 on card present & matching CID, <0 on err)
 *
 * Calls vfsNotifyDeviceStatus(0x800) when either the stock port == mcPort
 * check matches OR port 1 (SD2Vita) resumed cleanly, waking VFS ux0: waiters
 * without prematurely signaling 0x800 when no SD2Vita card is inserted.
 */

    .syntax unified
    .arch armv7-a
    .thumb
    .section .text.cave, "ax", %progbits

    .global _cave_start
    .thumb_func
_cave_start:
    cmp     r4, r0
    beq.n   .Lnotify_ux0
    cmp     r4, #1
    bne.n   .Ldone
    cmp     r9, #0
    bne.n   .Ldone

.Lnotify_ux0:
    push    {r3, lr}
    mov.w   r0, #0x800              /* MNT_ID_UX0 */
    blx     sdstor_vfs_notify_dev
    pop     {r3, pc}

.Ldone:
    bx      lr
