/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * processmgr_cave.S - Thumb-2 cave for 3.60/3.65-CEX os0:kd/processmgr.elf
 * (appended in seg0 slack).
 *
 * Copyright (C) 2026 shoui520
 *
 * Symbol supplied by patcher via --defsym:
 *   GAME_CDIALOG_PART_OFF : offset from g_shellPart to g_gameCDialogPart
 *                           (0x20 on 3.60-CEX, 0x24 on 3.65-CEX).
 *
 * Vector table:
 *   +0x00: cave_alias_cdram:
 *          aliases g_shellCdramPart ([r5]) = g_gameCdramPart ([r7]) so Game CDRAM
 *          gets the full 128 MiB at 0x20000000 while Shell budget remains valid.
 *   +0x04: cave_alias_shell (replacing bl CreateDefaultPhyMemPart):
 *          aliases g_shellPart ([r7]) = g_gameCDialogPart ([r7 + GAME_CDIALOG_PART_OFF])
 *          so Shell consumes 0 MiB of LPDDR2 while Shell budget remains valid.
 */

    .syntax unified
    .arch armv7-a
    .thumb
    .section .text.cave, "ax", %progbits

    .global _cave_start
_cave_start:
    b.w     cave_alias_cdram        /* +0x00 */
    b.w     cave_alias_shell        /* +0x04 */

cave_alias_cdram:
    ldr     r0, [r7, #0]            /* g_gameCdramPart */
    str     r0, [r5, #0]            /* g_shellCdramPart = g_gameCdramPart */
    movs    r0, #7                  /* displaced movs r0, #7 */
    ldr     r2, [r6, #0]            /* displaced ldr r2, [r6, #0] */
    bx      lr

cave_alias_shell:
    ldr     r0, [r7, #GAME_CDIALOG_PART_OFF]
    str     r0, [r7, #0]            /* g_shellPart = g_gameCDialogPart */
    movs    r0, #0                  /* return 0 (success) */
    bx      lr
