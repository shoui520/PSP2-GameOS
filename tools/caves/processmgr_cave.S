/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * processmgr_cave.S - Thumb-2 cave for 3.65-CEX os0:kd/processmgr.elf
 * (appended at seg0+0xc190).
 *
 * Vector table:
 *   +0x00: cave_alias_cdram (called from 0x810082ae):
 *          aliases g_shellCdramPart ([r5]) = g_gameCdramPart ([r7]) so Game CDRAM
 *          gets the full 128 MiB at 0x20000000 while Shell budget remains valid.
 *   +0x04: cave_alias_shell (called from 0x810081d8, replacing bl CreateDefaultPhyMemPart):
 *          aliases g_shellPart ([r7]) = g_gameCDialogPart ([r7 + 0x24]) so Shell
 *          consumes 0 MiB of LPDDR2 while Shell budget remains valid.
 */

    .syntax unified
    .arch armv7-a
    .thumb
    .section .text.cave, "ax", %progbits

    .global _cave_start
_cave_start:
    b.w     cave_alias_cdram        /* +0x00: from 0x810082ae */
    b.w     cave_alias_shell        /* +0x04: from 0x810081d8 */

cave_alias_cdram:
    ldr     r0, [r7, #0]            /* g_gameCdramPart */
    str     r0, [r5, #0]            /* g_shellCdramPart = g_gameCdramPart */
    movs    r0, #7                  /* displaced 0x810082ae */
    ldr     r2, [r6, #0]            /* displaced 0x810082b0 */
    bx      lr

cave_alias_shell:
    ldr     r0, [r7, #0x24]         /* g_gameCDialogPart (0x8100ef88 = 0x8100ef64 + 0x24) */
    str     r0, [r7, #0]            /* g_shellPart = g_gameCDialogPart */
    movs    r0, #0                  /* return 0 (success) */
    bx      lr
