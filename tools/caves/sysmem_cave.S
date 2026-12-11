/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * sysmem_cave.S - Thumb-2 alignment-promotion cave for 3.65-CEX os0:kd/sysmem.elf
 * (appended at seg0+0x2f280, slack up to seg1 at 0x81030000 = 3,456 bytes).
 *
 * Copyright (C) 2026 shoui520
 *
 * Unlocks both ARMv7 16 MiB Supersections (SceSysmem L1PageTableMap) and
 * SGX543 4 MiB variable GPU pages (SceGpuEs4 sceGpuMmuSelectPageTableSize)
 * by promoting large allocations (>= 4 MiB / >= 16 MiB) to 4 MiB / 16 MiB
 * VA and PA alignment with automatic fallback to stock 1 MiB alignment so
 * fragmented heaps never suffer false OOMs.
 *
 * Vector table (seg0+0x2f280):
 *   +0x00: cave_va_alloc    (bl from 0x8100bb12 -> PartitionAllocMemBlockInListByCommandRaw)
 *   +0x04: cave_phy_alloc   (bl from 0x8100e0f4 -> PhyMemPartAllocPhyPage1MCoreAssertRaw2)
 *   +0x08: cave_cdram_alloc (bl from 0x8100b8c2 -> PhyMemPartCdramAlloc)
 */

    .syntax unified
    .arch armv7-a
    .thumb
    .section .text.cave, "ax", %progbits

    .equ ALIGN_4M,                  0x00400000
    .equ ALIGN_16M,                 0x01000000

    .equ PART_DOMAIN_OFF,           0x50
    .equ CMD_SIZE_OFF,              0x10
    .equ CMD_OPT_ATTR_OFF,          0x28
    .equ ATTR_HAS_ALIGNMENT,        0x00000004
    .equ ATTR_NO_ALIGN,             0x00100000

    .equ PHYPART_FREELIST_OFF,      0x20
    .equ PHYPART_SEGMENTS_OFF,      0x7c
    .equ PHYPAGE_ORDER_MASK,        0x01f00000
    .equ PHYPAGE_FREE_FLAGS,        0xd0000000  /* SIZED_MASK | LINK_MORE */
    .equ PHYPAGE_ALLOC_FLAGS,       0xf0000000  /* SIZED_MASK | LINK_MASK */

    .global _cave_start
_cave_start:
    b.w     cave_va_alloc           /* +0x00: from 0x8100bb12 */
    b.w     cave_phy_alloc          /* +0x04: from 0x8100e0f4 */
    b.w     cave_cdram_alloc        /* +0x08: from 0x8100b8c2 */


/* ============================================================================
 * 1. cave_va_alloc(Partition *part, SceKernelAllocMemBlockCommand *cmd,
 *                  SceSize orig_align)
 *
 *    For domain-0 user partitions (UserMain, UserUncache) without explicit
 *    HAS_ALIGNMENT or NO_ALIGN, promotes VA alignment to 16 MiB (>= 16 MiB)
 *    or 4 MiB (>= 4 MiB), falling back 16 MiB -> 4 MiB -> orig_align.
 * ============================================================================ */
cave_va_alloc:
    ldrb.w  r3, [r0, #PART_DOMAIN_OFF]
    cbnz    r3, .Lva_orig_tail

    ldr     r3, [r1, #CMD_OPT_ATTR_OFF]
    tst.w   r3, #ATTR_NO_ALIGN
    bne     .Lva_orig_tail
    tst.w   r3, #ATTR_HAS_ALIGNMENT
    bne     .Lva_orig_tail

    ldr     r3, [r1, #CMD_SIZE_OFF]
    cmp.w   r3, #ALIGN_4M
    blo     .Lva_orig_tail

    push.w  {r4, r5, r6, r7, r8, lr}
    mov     r4, r0                  /* r4 = partition */
    mov     r5, r1                  /* r5 = command */
    mov     r6, r2                  /* r6 = orig_align */
    mov     r7, r3                  /* r7 = command->size */

    cmp.w   r7, #ALIGN_16M
    blo     .Lva_try_4m
    cmp.w   r6, #ALIGN_16M
    bhs     .Lva_try_orig

    mov     r0, r4
    mov     r1, r5
    mov.w   r2, #ALIGN_16M
    bl      sysmem_va_alloc_orig
    cmp     r0, #0
    bge     .Lva_done

.Lva_try_4m:
    cmp.w   r6, #ALIGN_4M
    bhs     .Lva_try_orig

    mov     r0, r4
    mov     r1, r5
    mov.w   r2, #ALIGN_4M
    bl      sysmem_va_alloc_orig
    cmp     r0, #0
    bge     .Lva_done

.Lva_try_orig:
    mov     r0, r4
    mov     r1, r5
    mov     r2, r6
    bl      sysmem_va_alloc_orig

.Lva_done:
    pop.w   {r4, r5, r6, r7, r8, pc}

.Lva_orig_tail:
    b.w     sysmem_va_alloc_orig


/* ============================================================================
 * 2. cave_phy_alloc(PhyMemPart *part, SceSize size, SceUInt32 flags,
 *                   PhyPage **pPage, SceUInt32 *pindex_out)
 *
 *    Caller holds part->lock. For exact requests >= 4 MiB, searches freeList
 *    from high PA downward (0x60000000 down) for a 16 MiB-aligned (if size >=
 *    16 MiB) or 4 MiB-aligned contiguous physical run, carving exact/top/
 *    bottom/interior cleanly and falling back to stock 1 MiB allocation.
 * ============================================================================ */
cave_phy_alloc:
    ubfx    ip, r1, #0, #20         /* non-1 MiB multiple -> stock error path */
    cmp.w   ip, #0
    bne     .Lphy_orig_tail

    cmp.w   r1, #ALIGN_4M           /* < 4 MiB -> stock low-end 1 MiB alloc */
    blo     .Lphy_orig_tail

    and.w   ip, r2, #0x30           /* partial-divide fallback (0x20) -> stock */
    cmp.w   ip, #0x20
    beq     .Lphy_orig_tail

    push.w  {r4-r11, r12, lr}       /* 40B (8B aligned); [sp, #40] = pindex_out */
    mov     r4, r0                  /* r4 = part */
    mov     r5, r1                  /* r5 = size */
    mov     r6, r2                  /* r6 = orig flags */
    mov     r7, r3                  /* r7 = pPage */
    ldr     r8, [sp, #40]           /* r8 = pindex_out */

    cmp.w   r5, #ALIGN_16M
    blo     .Lphy_try_4m
    mov.w   r0, #ALIGN_16M
    bl      try_phy_aligned_once
    cmp     r0, #0
    beq     .Lphy_done_ok

.Lphy_try_4m:
    mov.w   r0, #ALIGN_4M
    bl      try_phy_aligned_once
    cmp     r0, #0
    beq     .Lphy_done_ok

    /* Fallback: restore exact entry registers + stack and tail-branch to stock */
    mov     r0, r4
    mov     r1, r5
    mov     r2, r6
    mov     r3, r7
    pop.w   {r4-r11, r12, lr}
.Lphy_orig_tail:
    b.w     sysmem_phy1m_alloc_orig

.Lphy_done_ok:
    movs    r0, #0
    pop.w   {r4-r11, r12, pc}


/*
 * try_phy_aligned_once(r0 = align)
 *   Uses parent frame registers: r4=part, r5=size, r7=pPage, r8=pindex_out.
 *   Preserves r4-r11. Returns 0 on success, -1 if no aligned run fits.
 */
try_phy_aligned_once:
    push.w  {r6, r9, r10, r11, r12, lr}
    lsrs    r9, r0, #12             /* align_pages = align >> 12 */
    subs    r9, #1                  /* r9 = align_mask (0xFFF or 0x3FF) */

    ldr     r10, [r4, #PHYPART_FREELIST_OFF]    /* r10 = head */
    ldr     r6, [r10, #8]                       /* r6 = unit = head->prev */

.Ltry_walk:
    cmp     r6, r10
    beq     .Ltry_fail

    ldr     r11, [r6, #4]           /* r11 = unit->size */
    cmp     r11, r5
    blo     .Ltry_next

    ldr     r0, [r6, #0]
    ubfx    r0, r0, #0, #20         /* r0 = start_pidx */
    lsrs    r1, r11, #12            /* unit_pages */
    add     r1, r0, r1              /* r1 = end_pidx */
    lsrs    r2, r5, #12             /* r2 = size_pages */
    sub     r3, r1, r2              /* max_start = end_pidx - size_pages */
    bic     r3, r3, r9              /* r3 = alloc_pidx = max_start & ~align_mask */
    cmp     r3, r0
    bhs     .Ltry_found

.Ltry_next:
    ldr     r6, [r6, #8]            /* unit = unit->prev */
    b       .Ltry_walk

.Ltry_found:
    /*
     * Stack scratch (16B):
     *   [sp, #0] = prefix_size = (alloc_pidx - start_pidx) << 12
     *   [sp, #4] = suf_pidx    = alloc_pidx + size_pages
     *   [sp, #8] = suffix_size = (end_pidx - suf_pidx) << 12
     * Callee-saved:
     *   r6  = unit
     *   r9  = alloc_pidx
     *   r10 = alloc_page (resolved below)
     *   r11 = suf_page   (resolved below, or 0)
     */
    sub     sp, #16
    mov     r9, r3                  /* r9 = alloc_pidx */

    sub     r0, r3, r0              /* prefix_pages */
    lsls    r0, r0, #12
    str     r0, [sp, #0]            /* prefix_size */

    add     r2, r3, r2              /* suf_pidx = alloc_pidx + size_pages */
    str     r2, [sp, #4]

    sub     r1, r1, r2              /* suffix_pages = end_pidx - suf_pidx */
    lsls    r1, r1, #12
    str     r1, [sp, #8]            /* suffix_size */

    /* Step 1: resolve alloc_page before mutating any list state */
    cbnz    r0, .Llookup_alloc
    mov     r10, r6                 /* prefix == 0 -> alloc_page = unit */
    b       .Lresolve_suf

.Llookup_alloc:
    mov     r0, r4
    mov     r1, r9
    bl      get_phypage
    cmp     r0, #0
    beq     .Ltry_fail_pop16
    mov     r10, r0

    /* Step 2: resolve suf_page if suffix_size > 0 */
.Lresolve_suf:
    ldr     r0, [sp, #8]
    cbnz    r0, .Llookup_suf
    mov.w   r11, #0
    b       .Lcommit_split

.Llookup_suf:
    mov     r0, r4
    ldr     r1, [sp, #4]
    bl      get_phypage
    cmp     r0, #0
    beq     .Ltry_fail_pop16
    mov     r11, r0

    /* Step 3: initialize suf_page (if present) */
.Lcommit_split:
    cmp.w   r11, #0
    beq     .Lsuf_ready

    ldr     r0, [sp, #8]            /* suffix_size */
    ldr     r1, [sp, #4]            /* suf_pidx */
    str     r0, [r11, #4]           /* suf_page->size = suffix_size */
    ldr     r2, [r11, #0]
    and.w   r2, r2, #PHYPAGE_ORDER_MASK
    orr.w   r2, r2, #PHYPAGE_FREE_FLAGS
    orr     r2, r2, r1
    str     r2, [r11, #0]

.Lsuf_ready:
    /* Step 4: update freeList links across all 4 split cases */
    ldr     r0, [sp, #0]            /* prefix_size */
    cmp     r0, #0
    bne     .Lhas_prefix

    /* prefix == 0 */
    ldr     r1, [r6, #8]            /* prev = unit->prev */
    ldr     r2, [r6, #12]           /* next = unit->next */
    cmp.w   r11, #0
    bne     .Lcase_c_bottom

    /* Case A: exact match -> unlink unit */
    str     r2, [r1, #12]           /* prev->next = next */
    str     r1, [r2, #8]            /* next->prev = prev */
    b       .Lfinalize_alloc

.Lcase_c_bottom:
    /* Case C: bottom carve -> replace unit with suf_page */
    str     r1, [r11, #8]           /* suf_page->prev = prev */
    str     r2, [r11, #12]          /* suf_page->next = next */
    str     r11, [r1, #12]          /* prev->next = suf_page */
    str     r11, [r2, #8]           /* next->prev = suf_page */
    b       .Lfinalize_alloc

.Lhas_prefix:
    /* prefix > 0 -> shrink unit in place */
    str     r0, [r6, #4]            /* unit->size = prefix_size */
    cmp.w   r11, #0
    beq     .Lfinalize_alloc        /* Case B: top carve -> links unchanged */

    /* Case D: interior 3-way split -> insert suf_page right after unit */
    ldr     r2, [r6, #12]           /* next = unit->next */
    str     r6, [r11, #8]           /* suf_page->prev = unit */
    str     r2, [r11, #12]          /* suf_page->next = next */
    str     r11, [r2, #8]           /* next->prev = suf_page */
    str     r11, [r6, #12]          /* unit->next = suf_page */

.Lfinalize_alloc:
    /* Step 5: mark alloc_page allocated and write outputs */
    str     r5, [r10, #4]           /* alloc_page->size = size */
    ldr     r0, [r10, #0]
    and.w   r0, r0, #PHYPAGE_ORDER_MASK
    orr.w   r0, r0, #PHYPAGE_ALLOC_FLAGS
    orr     r0, r0, r9
    str     r0, [r10, #0]
    str     r10, [r7, #0]           /* *pPage = alloc_page */
    str     r9, [r8, #0]            /* *pindex_out = alloc_pidx */

    add     sp, #16
    movs    r0, #0
    pop.w   {r6, r9, r10, r11, r12, pc}

.Ltry_fail_pop16:
    add     sp, #16
.Ltry_fail:
    mov.w   r0, #-1
    pop.w   {r6, r9, r10, r11, r12, pc}


/*
 * get_phypage(r0 = PhyMemPart *part, r1 = pindex) -> r0 = PhyPage * (or 0)
 *   Clobbers r0, r1, r2, r3, ip only.
 */
get_phypage:
    ldr     r2, [r0, #PHYPART_SEGMENTS_OFF]
.Lseg_loop:
    cbz     r2, .Lseg_null
    ldr     r3, [r2, #0x18]         /* seg->pindexStart */
    cmp     r1, r3
    blo     .Lseg_next
    ldr     r3, [r2, #0x1c]         /* seg->pindexEnd */
    cmp     r1, r3
    blo     .Lseg_hit
.Lseg_next:
    ldr     r2, [r2, #0]            /* seg->next */
    b       .Lseg_loop

.Lseg_hit:
    ldr     r2, [r2, #0xc]          /* seg->tables (PhyPageTableMgr *) */
    ldr     r3, [r2, #0]            /* tables[0] */
    cbz     r3, .Ltbl_1
    ldr     ip, [r3, #0x1c]         /* table->pindexMin */
    cmp     r1, ip
    blo     .Ltbl_1
    ldr     ip, [r3, #0x20]         /* table->pindexMax */
    cmp     r1, ip
    blo     .Ltbl_hit

.Ltbl_1:
    ldr     r3, [r2, #4]            /* tables[1] */
    cbz     r3, .Lseg_null
    ldr     ip, [r3, #0x1c]
    cmp     r1, ip
    blo     .Lseg_null
    ldr     ip, [r3, #0x20]
    cmp     r1, ip
    bhs     .Lseg_null

.Ltbl_hit:
    ldr     r2, [r3, #0x18]         /* table->basePindex */
    ldr     r0, [r3, #0xc]          /* table->entries */
    sub     r2, r1, r2
    add.w   r0, r0, r2, lsl #2
    bx      lr

.Lseg_null:
    movs    r0, #0
    bx      lr


/* ============================================================================
 * 3. cave_cdram_alloc(PhyMemPart *part, SceSize size, SceSize align,
 *                     uintptr_t *pa_out)
 *
 *    When caller passes align == 0 and size >= 4 MiB, tries 16 MiB (if >= 16M)
 *    then 4 MiB alignment via PhyMemLowAlloc, falling back to align == 0.
 *    Combined with linear CDRAM VA = PA + 0x40000000, this aligns both VA+PA.
 * ============================================================================ */
cave_cdram_alloc:
    cbnz    r2, .Lcdram_orig_tail
    cmp.w   r1, #ALIGN_4M
    blo     .Lcdram_orig_tail

    push.w  {r4, r5, r6, r7, r8, lr}
    mov     r4, r0                  /* r4 = part */
    mov     r5, r1                  /* r5 = size */
    mov     r6, r3                  /* r6 = pa_out */

    cmp.w   r5, #ALIGN_16M
    blo     .Lcdram_try_4m

    mov     r0, r4
    mov     r1, r5
    mov.w   r2, #ALIGN_16M
    mov     r3, r6
    bl      sysmem_cdram_alloc_orig
    cmp     r0, #0
    bge     .Lcdram_done

.Lcdram_try_4m:
    mov     r0, r4
    mov     r1, r5
    mov.w   r2, #ALIGN_4M
    mov     r3, r6
    bl      sysmem_cdram_alloc_orig
    cmp     r0, #0
    bge     .Lcdram_done

    mov     r0, r4
    mov     r1, r5
    movs    r2, #0
    mov     r3, r6
    bl      sysmem_cdram_alloc_orig

.Lcdram_done:
    pop.w   {r4, r5, r6, r7, r8, pc}

.Lcdram_orig_tail:
    b.w     sysmem_cdram_alloc_orig
