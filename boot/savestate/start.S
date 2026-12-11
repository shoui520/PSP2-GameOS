/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Bare-metal 4-core entry/exit runtime for GameOS save-state payload.
 *
 * Copyright (C) 2026 shoui520
 *
 * Linked and loaded at 0x1C000000 (Compat SRAM, 2 MiB):
 *   0x1C000000..0x1C07FFFF : WBWA cached code/rodata/data/bss
 *   0x1C080000..0x1C083FFF : WBWA cached GameosSaveStateArgs
 *   0x1C084000..0x1C0FFFFF : WBWA cached Core 0 stack (sp = 0x1C100000)
 *   0x1C100000..0x1C1FFFFF : Normal Non-Cacheable (L1 table, ADMA2 ring,
 *                            4-core sync struct, DMA bounce, extent table)
 *
 * Flow:
 *   1. All 4 cores mask IRQs, disable MMU/caches, and invalidate L1 I/D/BP/TLB.
 *   2. Cores 1..3 signal enter_flag[cpu] in NC sync memory and sleep in WFE.
 *   3. Core 0 waits for cores 1..3, flushes PL310 L2 (SMC 0x16a), enables
 *      CDRAM (SMC 0x117), clears .bss, builds the 1:1 L1 table at 0x1C100000,
 *      enables MMU + L1 I/D + branch prediction, and invokes savestate_main().
 *   4. On return, Core 0 cleans+invalidates all L1 D-cache (DCCISW) and L2
 *      (SMC 0x16a), disables MMU/caches, invalidates I/BP/TLB, wakes cores
 *      1..3 via exit_go, performs a tight exit barrier, and all 4 cores jump
 *      to compatSramResume at 0x1F000000.
 */

	.syntax unified
	.cpu cortex-a9
	.arm
	.section .text.start, "ax", %progbits
	.global _start

#define PA_STACK_TOP		0x1C100000
#define PA_L1_TABLE			0x1C100000
#define PA_SYNC				0x1C108000
#define PA_RESUME			0x1F000000

/* Sync struct offsets inside PA_SYNC (GameosSaveStateSync) */
#define SYNC_ENTER_FLAG		0x00
#define SYNC_EXIT_GO		0x10
#define SYNC_EXIT_READY		0x14
#define SYNC_EXIT_RELEASE	0x24

/* SCTLR values:
 *   OFF = ARMv7 RAO/SBOP bits only (MMU=0, D=0, Z=0, I=0, A=0, TRE=0, AFE=0)
 *   ON  = OFF | M(0) | C(2) | Z(11) | I(12)
 */
#define SCTLR_MMU_OFF		0x00C50078
#define SCTLR_MMU_ON		0x00C5187D
#define DACR_ALL_CLIENT		0x55555555

/* ARMv7 short-descriptor L1 1 MiB section attributes (TRE=0, AFE=0) */
#define L1_SECT_WBWA		0x00011C0E	/* TEX=1 C=1 B=1 S=1 AP=11 XN=0 */
#define L1_SECT_NC			0x00011C02	/* TEX=1 C=0 B=0 S=1 AP=11 XN=0 */
#define L1_SECT_DEVICE		0x00000C12	/* TEX=0 C=0 B=0 S=0 AP=11 XN=1 (SO) */

_start:
	cpsid	aif, #0x13
	clrex

	/* Disable MMU, caches, and branch prediction */
	ldr		r0, =SCTLR_MMU_OFF
	mcr		p15, 0, r0, c1, c0, 0
	dsb		sy
	isb		sy

	/* Invalidate local I-cache, L1 D-cache (4 ways x 256 sets), BP, TLB */
	mov		r0, #0
	mcr		p15, 0, r0, c7, c5, 0		/* ICIALLU */
	mcr		p15, 0, r0, c7, c5, 6		/* BPIALL */
	dsb		sy
	bl		l1_dcache_inv_all
	mov		r0, #0
	mcr		p15, 0, r0, c8, c7, 0		/* TLBIALL */
	mcr		p15, 0, r0, c2, c0, 2		/* TTBCR = 0 */
	dsb		sy
	isb		sy

	/* r4 = CPU ID (0..3), r5 = PA_SYNC */
	mrc		p15, 0, r4, c0, c0, 5
	and		r4, r4, #3
	ldr		r5, =PA_SYNC

	cmp		r4, #0
	bne		secondary_enter

	/* Core 0: wait for cores 1..3 to disable MMU & park in Compat SRAM */
core0_wait_enter:
	ldr		r1, [r5, #(SYNC_ENTER_FLAG + 4)]
	ldr		r2, [r5, #(SYNC_ENTER_FLAG + 8)]
	ldr		r3, [r5, #(SYNC_ENTER_FLAG + 12)]
	and		r1, r1, r2
	and		r1, r1, r3
	cmp		r1, #0
	wfeeq
	beq		core0_wait_enter

	/* Clean + invalidate PL310 L2 cache (SMC 0x16a, r0 = 1) */
	mov		r0, #1
	movw	r12, #0x016A
	smc		#0
	dsb		sy

	/* Enable CDRAM before accessing 0x20000000..0x27FFFFFF (SMC 0x117) */
	movw	r12, #0x0117
	smc		#0
	dsb		sy

	/* Zero .bss */
	ldr		r0, =__bss_start
	ldr		r1, =__bss_end
	mov		r2, #0
bss_loop:
	cmp		r0, r1
	strlo	r2, [r0], #4
	blo		bss_loop

	/* Build 1:1 L1 page table at PA_L1_TABLE (16 KiB, non-cacheable) */
	bl		build_l1_page_table

	/* Enable MMU + L1 I/D caches + branch prediction on Core 0 */
	ldr		r0, =PA_L1_TABLE
	mcr		p15, 0, r0, c2, c0, 0		/* TTBR0 (NC walk) */
	mcr		p15, 0, r0, c2, c0, 1		/* TTBR1 */
	mov		r0, #0
	mcr		p15, 0, r0, c2, c0, 2		/* TTBCR = 0 */
	ldr		r0, =DACR_ALL_CLIENT
	mcr		p15, 0, r0, c3, c0, 0		/* DACR */
	mov		r0, #0
	mcr		p15, 0, r0, c8, c7, 0		/* TLBIALL */
	mcr		p15, 0, r0, c7, c5, 0		/* ICIALLU */
	mcr		p15, 0, r0, c7, c5, 6		/* BPIALL */
	dsb		sy
	isb		sy

	ldr		r0, =SCTLR_MMU_ON
	mcr		p15, 0, r0, c1, c0, 0
	dsb		sy
	isb		sy

	/* Enter C payload on Core 0 stack (SVC mode) */
	ldr		sp, =PA_STACK_TOP
	bl		savestate_main

	/* Clean + invalidate ALL L1 D-cache lines before turning off caches */
	bl		l1_dcache_clean_inv_all
	dsb		sy

	/* Turn off MMU, caches, and branch prediction on Core 0 */
	ldr		r0, =SCTLR_MMU_OFF
	mcr		p15, 0, r0, c1, c0, 0
	dsb		sy
	isb		sy

	/* Drain any residual dirty L1 line after C=0 before flushing PL310 L2 */
	bl		l1_dcache_clean_inv_all
	dsb		sy

	/* Clean + invalidate PL310 L2 cache so DRAM/CDRAM/SRAM are coherent */
	mov		r0, #1
	movw	r12, #0x016A
	smc		#0
	dsb		sy

	mov		r0, #0
	mcr		p15, 0, r0, c7, c5, 0		/* ICIALLU */
	mcr		p15, 0, r0, c7, c5, 6		/* BPIALL */
	mcr		p15, 0, r0, c8, c7, 0		/* TLBIALL */
	dsb		sy
	isb		sy

	/* Wake cores 1..3 for synchronized resume */
	ldr		r5, =PA_SYNC
	mov		r0, #1
	str		r0, [r5, #SYNC_EXIT_GO]
	dsb		sy
	sev

	/* Wait until cores 1..3 have invalidated their caches and are ready */
core0_wait_exit:
	ldr		r1, [r5, #(SYNC_EXIT_READY + 4)]
	ldr		r2, [r5, #(SYNC_EXIT_READY + 8)]
	ldr		r3, [r5, #(SYNC_EXIT_READY + 12)]
	and		r1, r1, r2
	and		r1, r1, r3
	cmp		r1, #0
	wfeeq
	beq		core0_wait_exit

	/* Release all cores into compatSramResume (0x1F000000) */
	mov		r0, #1
	str		r0, [r5, #SYNC_EXIT_RELEASE]
	dsb		sy
	sev

	ldr		lr, =PA_RESUME
	bx		lr

secondary_enter:
	/* Announce arrival to Core 0 */
	add		r1, r5, #SYNC_ENTER_FLAG
	mov		r0, #1
	str		r0, [r1, r4, lsl #2]
	dsb		sy
	sev

	/* Sleep until Core 0 finishes save/load and flushes caches */
secondary_wait_go:
	ldr		r0, [r5, #SYNC_EXIT_GO]
	cmp		r0, #0
	wfeeq
	beq		secondary_wait_go

	/* Invalidate local I-cache, D-cache, BP, TLB after potential RAM load */
	mov		r0, #0
	mcr		p15, 0, r0, c7, c5, 0		/* ICIALLU */
	mcr		p15, 0, r0, c7, c5, 6		/* BPIALL */
	dsb		sy
	bl		l1_dcache_inv_all
	mov		r0, #0
	mcr		p15, 0, r0, c8, c7, 0		/* TLBIALL */
	dsb		sy
	isb		sy

	/* Signal exit readiness */
	add		r1, r5, #SYNC_EXIT_READY
	mov		r0, #1
	str		r0, [r1, r4, lsl #2]
	dsb		sy
	sev

	/* Wait for simultaneous release */
secondary_wait_release:
	ldr		r0, [r5, #SYNC_EXIT_RELEASE]
	cmp		r0, #0
	wfeeq
	beq		secondary_wait_release

	ldr		lr, =PA_RESUME
	bx		lr

/*
 * build_l1_page_table:
 *   Constructs a 16 KiB 1:1 L1 section table at PA_L1_TABLE:
 *     0x1C0        -> WBWA cached (payload + args + stack)
 *     0x1C1        -> Normal NC   (L1 table + ADMA2 + sync + DMA + extents)
 *     0x1F0..0x1FF -> Normal NC   (compatSramResume + context + Venezia SPRAM)
 *     0x200..0x27F -> WBWA cached (128 MiB CDRAM)
 *     0x402..0x5FF -> WBWA cached (510 MiB LPDDR2)
 *     0xE00..0xE3F -> Strongly-Ordered Device (SPI0, SDIF1, GPIO, Pervasive)
 */
build_l1_page_table:
	mov		r7, lr
	ldr		r0, =PA_L1_TABLE
	mov		r1, #0
	mov		r2, #0x1000
1:
	str		r1, [r0], #4
	subs	r2, r2, #1
	bne		1b

	ldr		r0, =PA_L1_TABLE

	/* 0x1C0: WBWA cached */
	ldr		r1, =(0x1C000000 | L1_SECT_WBWA)
	str		r1, [r0, #(0x1C0 * 4)]

	/* 0x1C1: Normal Non-Cacheable */
	ldr		r1, =(0x1C100000 | L1_SECT_NC)
	str		r1, [r0, #(0x1C1 * 4)]

	/* 0x1F0..0x1FF: Normal Non-Cacheable */
	mov		r1, #0x1F0
	mov		r2, #0x200
	ldr		r3, =L1_SECT_NC
	bl		map_l1_range

	/* 0x200..0x27F: CDRAM WBWA cached */
	mov		r1, #0x200
	mov		r2, #0x280
	ldr		r3, =L1_SECT_WBWA
	bl		map_l1_range

	/* 0x402..0x5FF: LPDDR2 WBWA cached */
	movw	r1, #0x402
	movw	r2, #0x600
	ldr		r3, =L1_SECT_WBWA
	bl		map_l1_range

	/* 0xE00..0xE3F: SoC MMIO Device */
	movw	r1, #0xE00
	movw	r2, #0xE40
	ldr		r3, =L1_SECT_DEVICE
	bl		map_l1_range

	bx		r7

/* map_l1_range(r0=l1_base, r1=idx_start, r2=idx_end, r3=attr) */
map_l1_range:
	cmp		r1, r2
	bxhs	lr
	orr		r12, r3, r1, lsl #20
	str		r12, [r0, r1, lsl #2]
	add		r1, r1, #1
	b		map_l1_range

/* Cortex-A9 32 KiB L1 D-cache: 4 ways (bits 31:30), 256 sets (bits 12:5) */
l1_dcache_inv_all:
	mov		r0, #0
1:
	mov		r1, #0
2:
	orr		r2, r1, r0
	mcr		p15, 0, r2, c7, c6, 2		/* DCISW */
	add		r1, r1, #0x40000000
	cmp		r1, #0
	bne		2b
	add		r0, r0, #0x20
	cmp		r0, #0x2000
	bne		1b
	dsb		sy
	bx		lr

l1_dcache_clean_inv_all:
	mov		r0, #0
1:
	mov		r1, #0
2:
	orr		r2, r1, r0
	mcr		p15, 0, r2, c7, c14, 2		/* DCCISW */
	add		r1, r1, #0x40000000
	cmp		r1, #0
	bne		2b
	add		r0, r0, #0x20
	cmp		r0, #0x2000
	bne		1b
	dsb		sy
	bx		lr

	.ltorg
