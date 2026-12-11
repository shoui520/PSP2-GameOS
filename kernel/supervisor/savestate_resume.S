/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * ARMv7 4-core resume trampoline inside gameos.skprx for SAVE state capture.
 *
 * Copyright (C) 2026 shoui520
 *
 * Installed into SceSysconResumeContext->resume_func_vaddr when GameOS performs
 * a soft reset for saving state. Entered on all 4 cores from compatSramResume
 * (0x1F000000) with GameOS kernel MMU active and 0x1C000000, 0x1C100000, and
 * 0x1F000000 mapped 1:1 Normal Non-Cacheable.
 *
 * Core 0 restores SceSysconResumeContext->resume_func_vaddr at 0x1F001000 + 0xC
 * to the original SceKernelSuspend entry, zeros GameosSaveStateSync at
 * 0x1C108000, copies GameosSaveStateArgs -> 0x1C080000 and savestate.bin ->
 * 0x1C000000, flushes I-cache, and releases all 4 cores into 0x1C000000.
 */

	.syntax unified
	.cpu cortex-a9
	.arm
	.text
	.align 4

#define PA_PAYLOAD			0x1C000000
#define PA_ARGS				0x1C080000
#define PA_SYNC				0x1C108000
#define PA_CONTEXT			0x1F001000
#define CTX_OFF_RESUME_FN	0x0C
#define SYNC_CLEAR_BYTES	0x40

	.extern g_ss_ori_resume_fn
	.extern g_ss_pargs
	.extern g_ss_pargs_size
	.extern g_ss_payload_ptr
	.extern g_ss_payload_size
	.extern g_ss_tramp_arrived
	.extern g_ss_tramp_go

	.global gameos_savestate_resume_trampoline
	.type gameos_savestate_resume_trampoline, %function
gameos_savestate_resume_trampoline:
	dsb		sy

	/* r4 = CPU ID (0..3) */
	mrc		p15, 0, r4, c0, c0, 5
	and		r4, r4, #3

	/* Signal g_ss_tramp_arrived[cpu] = 1 */
	ldr		r5, =g_ss_tramp_arrived
	mov		r0, #1
	str		r0, [r5, r4, lsl #2]
	dsb		sy
	sev

	cmp		r4, #0
	bne		secondary_wait

	/* Core 0: wait for cores 1..3 */
core0_wait:
	ldr		r1, [r5, #4]
	ldr		r2, [r5, #8]
	ldr		r3, [r5, #12]
	and		r1, r1, r2
	and		r1, r1, r3
	cmp		r1, #0
	wfeeq
	beq		core0_wait

	/* Restore original resume_func_vaddr inside SceSysconResumeContext */
	ldr		r0, =g_ss_ori_resume_fn
	ldr		r0, [r0]
	ldr		r1, =PA_CONTEXT
	str		r0, [r1, #CTX_OFF_RESUME_FN]

	/* Zero bare-metal 4-core sync struct at 0x1C108000 */
	ldr		r0, =PA_SYNC
	mov		r1, #0
	mov		r2, #SYNC_CLEAR_BYTES
zero_sync:
	str		r1, [r0], #4
	subs	r2, r2, #4
	bne		zero_sync

	/* Copy GameosSaveStateArgs -> 0x1C080000 */
	ldr		r0, =PA_ARGS
	ldr		r1, =g_ss_pargs
	ldr		r2, =g_ss_pargs_size
	ldr		r2, [r2]
	bl		copy_words

	/* Copy savestate.bin -> 0x1C000000 */
	ldr		r0, =PA_PAYLOAD
	ldr		r1, =g_ss_payload_ptr
	ldr		r1, [r1]
	ldr		r2, =g_ss_payload_size
	ldr		r2, [r2]
	bl		copy_words

	dsb		sy
	mov		r0, #0
	mcr		p15, 0, r0, c7, c5, 0		/* ICIALLU */
	mcr		p15, 0, r0, c7, c5, 6		/* BPIALL */
	dsb		sy
	isb		sy

	/* Release cores 1..3 */
	ldr		r6, =g_ss_tramp_go
	mov		r0, #1
	str		r0, [r6]
	dsb		sy
	sev
	b		jump_payload

secondary_wait:
	ldr		r6, =g_ss_tramp_go
1:
	ldr		r0, [r6]
	cmp		r0, #0
	wfeeq
	beq		1b

	dsb		sy
	mov		r0, #0
	mcr		p15, 0, r0, c7, c5, 0		/* ICIALLU */
	mcr		p15, 0, r0, c7, c5, 6		/* BPIALL */
	dsb		sy
	isb		sy

jump_payload:
	ldr		lr, =PA_PAYLOAD
	bx		lr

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
