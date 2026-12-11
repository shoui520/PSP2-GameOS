/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * net_ps_cave.S - Thumb-2 cave for 3.65-CEX bootimage/net_ps.elf
 * (appended at seg0+0x2ded0).
 *
 * Copyright (C) 2026 shoui520
 *
 * Entered via b.w from 0x81010ac0 at the tail of loopattach() after
 * if_attach(loif). Brings up lo0 with IFF_UP, IPv4 127.0.0.1/255.0.0.0,
 * and the loopback route at kernel boot so localhost sockets work without
 * SceShell's netCtlSetupLoopback().
 *
 * Entry state: r0 = r4 = &loif[0], stack frame = {r3, r4, r5, r6, r7, lr}.
 */

	.syntax unified
	.arch armv7-a
	.thumb
	.section .text.cave, "ax", %progbits

	.global _cave_start
_cave_start:
cave_lo0_init:
	bl	net_ps_if_alloc_sadl	/* displaced 0x81010ac0: if_alloc_sadl(loif) */

	/* loif->if_flags |= IFF_UP (1) */
	ldr	r0, [r4, #0x30]
	orr	r0, r0, #1
	str	r0, [r4, #0x30]

	/* Zero 64-byte struct ifaliasreq on stack */
	sub	sp, #64
	mov	r0, sp
	movs	r1, #0
	movs	r2, #16
.Lzero:
	str	r1, [r0], #4
	subs	r2, #1
	bne.n	.Lzero

	/* ifra_name = "lo0" */
	movw	r0, #0x6f6c		/* "lo" */
	movt	r0, #0x0030		/* "0\0" */
	str	r0, [sp, #0]

	/* ifra_addr = { sin_len=16, sin_family=AF_INET(2), sin_addr=127.0.0.1 } */
	movw	r0, #0x0210
	str	r0, [sp, #16]
	movw	r1, #0x007f
	movt	r1, #0x0100		/* 0x0100007f = 127.0.0.1 */
	str	r1, [sp, #20]

	/* ifra_mask = { sin_len=16, sin_family=AF_INET(2), sin_addr=255.0.0.0 } */
	str	r0, [sp, #48]
	movs	r1, #0xff		/* 0x000000ff = 255.0.0.0 */
	str	r1, [sp, #52]

	/* in_control_internal(SIOCAIFADDR, &ifra, loif, non_null_proc) */
	movw	r0, #0x691a
	movt	r0, #0x8040		/* SIOCAIFADDR = 0x8040691a */
	mov	r1, sp
	mov	r2, r4
	mov	r3, sp
	bl	net_ps_in_control

	add	sp, #64
	pop	{r3, r4, r5, r6, r7, pc}
