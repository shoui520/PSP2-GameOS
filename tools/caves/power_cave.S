/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * power_cave.S - Thumb-2 cave for 3.65-CEX bootimage/power.elf
 * (appended at seg0+0xa9a0).
 *
 * Copyright (C) 2026 shoui520
 *
 * Entered via b.w from 0x810030ee inside scePowerSetArmClockFrequency(),
 * immediately after `cmp.w r5, #444` (r5 = requested frequency in MHz).
 *
 * Extends the ARM frequency selector ladder to accept 445..500 MHz via
 * hardware clock selector 9 (494 MHz ARM / 247 MHz L2), backed by
 * voltageIndex[9] = 1 (factory-fused 444 MHz rail armVoltageTable[1]).
 */

	.syntax unified
	.arch armv7-a
	.thumb
	.section .text.cave, "ax", %progbits

	.global _cave_start
_cave_start:
cave_arm_500:
	bgt.n	.Lcheck_500
	movs	r7, #14			/* selector 14: 444 MHz ARM / 444 MHz L2 */
	b.w	power_arm_apply

.Lcheck_500:
	cmp.w	r5, #500
	bgt.n	.Linvalid
	movs	r7, #9			/* selector 9: 500 (494) MHz ARM / 247 MHz L2 */
	b.w	power_arm_apply

.Linvalid:
	b.w	power_arm_inval
