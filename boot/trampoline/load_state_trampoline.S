/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * ARMv7 4-core warm-reset trampoline for loading a GameOS save state from stock OS.
 *
 * Copyright (C) 2026 shoui520
 *
 * Entered on all 4 cores from SKBL's compatSramResume at VA == PA == stage_pa
 * in ARM Supervisor mode with IRQs masked and our 1:1 non-cacheable L1 page
 * table active in TTBR0.
 *
 * Core 0 waits for cores 1..3, zeros GameosSaveStateSync at 0x1C108000, copies
 * GameosSaveStateArgs -> 0x1C080000 and savestate.bin -> 0x1C000000, flushes
 * I-cache, and releases all 4 cores into savestate.bin at 0x1C000000.
 */

	.syntax unified
	.arm
	.section .text.start, "ax", %progbits
	.global _start

#define OFF_TRAMP_HDR		0x08200
#define PA_PAYLOAD			0x1C000000
#define PA_ARGS				0x1C080000
#define PA_SYNC				0x1C108000
#define SYNC_CLEAR_BYTES	0x40

_start:
	cpsid	aif, #0x13
	clrex

	adr		r5, _start

	/* Disable MMU, caches, and branch prediction */
	mov		r0, #0
	mcr		p15, 0, r0, c1, c0, 0
	dsb		sy
	isb		sy

	mcr		p15, 0, r0, c7, c5, 0		/* ICIALLU */
	mcr		p15, 0, r0, c7, c5, 6		/* BPIALL */
	mcr		p15, 0, r0, c8, c7, 0		/* TLBIALL */
	dsb		sy
	isb		sy

	/* r4 = CPU ID (0..3), r6 = &GameosLoadTrampHeader */
	mrc		p15, 0, r4, c0, c0, 5
	and		r4, r4, #3
	add		r6, r5, #OFF_TRAMP_HDR

	/* Signal arrived[cpu] = 1 (offset 0x14 inside GameosLoadTrampHeader) */
	add		r1, r6, #0x14
	mov		r0, #1
	str		r0, [r1, r4, lsl #2]
	dsb		sy
	sev

	cmp		r4, #0
	bne		secondary_wait

	/* Core 0: wait for cores 1..3 */
wait_cores:
	ldr		r0, [r1, #4]
	ldr		r2, [r1, #8]
	ldr		r3, [r1, #12]
	and		r0, r0, r2
	and		r0, r0, r3
	cmp		r0, #0
	wfeeq
	beq		wait_cores

	/* Zero GameosSaveStateSync at 0x1C108000 */
	ldr		r0, =PA_SYNC
	mov		r1, #0
	mov		r2, #SYNC_CLEAR_BYTES
zero_sync:
	str		r1, [r0], #4
	subs	r2, r2, #4
	bne		zero_sync

	/* Copy GameosSaveStateArgs -> 0x1C080000 */
	ldr		r0, =PA_ARGS
	ldr		r1, [r6, #0x08]				/* args_off */
	add		r1, r5, r1
	ldr		r2, [r6, #0x0C]				/* args_size */
	bl		copy_words

	/* Copy savestate.bin -> 0x1C000000 */
	ldr		r0, =PA_PAYLOAD
	ldr		r1, [r6, #0x00]				/* payload_off */
	add		r1, r5, r1
	ldr		r2, [r6, #0x04]				/* payload_size */
	bl		copy_words

	dsb		sy
	mov		r0, #0
	mcr		p15, 0, r0, c7, c5, 0		/* ICIALLU */
	mcr		p15, 0, r0, c7, c5, 6		/* BPIALL */
	dsb		sy
	isb		sy

	/* Release cores 1..3 */
	mov		r0, #1
	str		r0, [r6, #0x10]				/* go_flag = 1 */
	dsb		sy
	sev
	b		jump_payload

secondary_wait:
	ldr		r0, [r6, #0x10]				/* go_flag */
	cmp		r0, #0
	wfeeq
	beq		secondary_wait

	dsb		sy
	mov		r0, #0
	mcr		p15, 0, r0, c7, c5, 0		/* ICIALLU */
	mcr		p15, 0, r0, c7, c5, 6		/* BPIALL */
	dsb		sy
	isb		sy

jump_payload:
	ldr		r0, =PA_PAYLOAD
	bx		r0

/* copy_words(r0=dst, r1=src, r2=len): rounds len up to 4 bytes */
copy_words:
	add		r2, r2, #3
	bic		r2, r2, #3
	cmp		r2, #0
	bxeq	lr
1:
	ldr		r3, [r1], #4
	str		r3, [r0], #4
	subs	r2, r2, #4
	bne		1b
	bx		lr

	.ltorg
