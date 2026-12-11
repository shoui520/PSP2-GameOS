/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * sysmodule_net_cave.S - Thumb-2 cave for 3.65-CEX bootimage/sysmodule.elf
 * (appended at seg0+0x2d80).
 *
 * Copyright (C) 2026 shoui520
 *
 * Called via bl from 0x8100003e inside sysmoduleLoadLib(), replacing the
 * second memcpy(proc->path + prefixLen, lib->name, lib->nameLen).
 * When loading "libnetctl.suprx", rewrites proc->path (r7) to
 * "ur0:gameos/us/libnetctl.suprx" so GameOS's offline-safe SceLibNetCtl
 * is loaded non-shared in place of stock vs0:sys/external/libnetctl.suprx.
 */

	.syntax unified
	.arch armv7-a
	.thumb
	.section .text.cave, "ax", %progbits

	.global _cave_start
_cave_start:
cave_netctl_path:
	push	{r4, lr}
	blx	sysmod_memcpy		/* displaced 0x8100003e */

	ldr	r0, [r5, #0]		/* lib->name */
	ldr	r1, [r0, #0]
	movw	r2, #0x696c		/* "li" */
	movt	r2, #0x6e62		/* "bn" */
	cmp	r1, r2
	bne.n	.Ldone

	ldr	r1, [r0, #4]
	movw	r2, #0x7465		/* "et" */
	movt	r2, #0x7463		/* "ct" */
	cmp	r1, r2
	bne.n	.Ldone

	ldr	r1, [r0, #8]
	movw	r2, #0x2e6c		/* "l." */
	movt	r2, #0x7573		/* "su" */
	cmp	r1, r2
	bne.n	.Ldone

	mov	r0, r7			/* proc->path */
	adr.w	r1, .Lpath_netctl
	movs	r2, #30			/* sizeof("ur0:gameos/us/libnetctl.suprx") */
	blx	sysmod_memcpy

.Ldone:
	pop	{r4, pc}

	.balign 4
.Lpath_netctl:
	.asciz	"ur0:gameos/us/libnetctl.suprx"
	.balign 4
