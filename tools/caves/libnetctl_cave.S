/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * libnetctl_cave.S - Thumb-2 cave for 3.65-CEX vs0:sys/external/libnetctl.elf
 * (appended at seg0+0xc3b0).
 *
 * Copyright (C) 2026 shoui520
 *
 * Vector table:
 *   +0x00: cave_get_svc - returns &g_offline_svc with a relocated vtable
 *          pointing at offline_request() so every netCtlIpc*() call completes
 *          cleanly without contacting SceShell (even when SceShellSvc returns
 *          its valid disconnected IPMI::Client object).
 *   +0x04: cave_ev_ok   - stubs SceShellSvc event register/unregister/poll/get
 *          to return 0 without contacting SceShell.
 *
 * Relocated data (2 form=0 R_ARM_ABS32 entries appended to PT_SCE_RELA):
 *   +0x08: g_offline_svc.vtable -> seg0 + cave_off + 0x0c
 *   +0x20: g_offline_vtable[5]  -> (seg0 + cave_off + 0x24) | 1
 */

	.syntax unified
	.arch armv7-a
	.thumb
	.section .text.cave, "ax", %progbits

	.global _cave_start
_cave_start:
	b.w	cave_get_svc		/* +0x00 */
	b.w	cave_ev_ok		/* +0x04 */

	.balign 4
g_offline_svc:
	.word	0			/* +0x08: relocated -> g_offline_vtable (+0x0c) */
g_offline_vtable:
	.word	0			/* +0x0c: slot 0 */
	.word	0			/* +0x10: slot 1 */
	.word	0			/* +0x14: slot 2 */
	.word	0			/* +0x18: slot 3 */
	.word	0			/* +0x1c: slot 4 */
	.word	0			/* +0x20: slot 5 (offset +20) -> offline_request | 1 */

/*
 * +0x24: int offline_request(svc, cmd, in, inCount, result_ptr, out, outCount)
 * AAPCS: r0=svc, r1=cmd, r2=in, r3=inCount,
 *        [sp,#0]=result_ptr, [sp,#4]=out, [sp,#8]=outCount
 */
	.thumb_func
offline_request:
	ldr	r2, [sp, #0]		/* result_ptr */
	movw	r3, #0x0000
	movt	r3, #0x0002		/* 0x20000: netCtlIpcInit */
	cmp	r1, r3
	beq.n	.Lret_zero
	adds	r3, #1			/* 0x20001: netCtlIpcTerm */
	cmp	r1, r3
	beq.n	.Lret_zero
	adds	r3, #12			/* 0x2000D: netCtlIpcInetGetState */
	cmp	r1, r3
	beq.n	.Lret_disconnected
	adds	r3, #1			/* 0x2000E: netCtlIpcAdhocGetState */
	cmp	r1, r3
	beq.n	.Lret_disconnected

	/* Other IPC requests report SCE_NET_CTL_ERROR_NOT_AVAIL (0x8041210A) */
	cbz	r2, .Ldone
	movw	r3, #0x210a
	movt	r3, #0x8041
	str	r3, [r2, #0]
	b.n	.Ldone

.Lret_disconnected:
	ldr	r3, [sp, #4]		/* NetCtlSvcOutBuffer *out */
	cbz	r3, .Lret_zero
	ldr	r3, [r3, #0]		/* out[0].address */
	cbz	r3, .Lret_zero
	movs	r0, #0			/* SCE_NET_CTL_STATE_DISCONNECTED */
	str	r0, [r3, #0]

.Lret_zero:
	cbz	r2, .Ldone
	movs	r0, #0
	str	r0, [r2, #0]

.Ldone:
	movs	r0, #0
	bx	lr

	.thumb_func
cave_get_svc:
	adr.w	r0, g_offline_svc
	bx	lr

	.thumb_func
cave_ev_ok:
	movs	r0, #0
	bx	lr
