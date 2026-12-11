/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * authmgr_cave.S - Position-independent Thumb-2 fSELF bypass cave for
 * 3.65-CEX os0:kd/authmgr.elf (appended at seg0+0x1910, slack up to 0x2000).
 *
 * Copyright (C) 2026 shoui520
 *
 * Uses AuthMgrPacketArea.reserved[0x30] at [area + 0x190] for per-session state:
 *   [area + 0x190] : uint32_t is_fself (0 or 1)
 *   [area + 0x194] : uint8_t  seg_comp[8] (1=plain, 2=zlib)
 */

    .syntax unified
    .arch armv7-a
    .thumb
    .section .text.cave, "ax", %progbits

/* Fixed vector table at start of cave (seg0+0x1910) */
    .global _cave_start
_cave_start:
    b.w     cave_auth_header        /* +0x00: from 0x810007e8 */
    b.w     cave_setup_segment      /* +0x04: from 0x81000972 */
    b.w     cave_auth_segment       /* +0x08: from 0x810009cc */
    b.w     cave_auth_send          /* +0x0c: bl from 0x81000854 */

/* ============================================================================
 * 1. cave_auth_header (entered from 0x810007e8)
 *    Live regs from AuthHeader:
 *      r6  = SelfAuthRequest *auth
 *      r7  = &__stack_chk_guard (preserve)
 *      r8  = const uint8_t *header
 *      r9  = AuthMgrPacketArea *area
 *      sl  = SceSize size
 * ============================================================================ */
cave_auth_header:
    /* Clear is_fself = 0 first */
    movs    r0, #0
    str.w   r0, [r9, #0x190]

    /* Check size >= 0xA0, magic == "SCE\0", header[8] & 0x80 */
    cmp     sl, #0xA0
    blo     .Lreal_header
    ldr.w   r0, [r8, #0]
    ldr     r1, .Lsce_magic
    cmp     r0, r1
    bne     .Lreal_header
    ldrsb.w r0, [r8, #8]
    cmp     r0, #0
    bge     .Lreal_header

    /* fSELF detected: save segment compression flags at [r9 + 0x194..0x19B] */
    push    {r4, r5}
    add.w   r4, r9, #0x194
    movs    r0, #1
    movs    r1, #0
.Linit_comp:
    strb    r0, [r4, r1]
    adds    r1, #1
    cmp     r1, #8
    blo     .Linit_comp

    ldr.w   r0, [r8, #0x40]         /* elf_offset */
    add     r0, r8
    ldrh    r2, [r0, #0x2C]         /* e_phnum */
    cmp     r2, #8
    it      hi
    movhi   r2, #8
    ldr.w   r3, [r8, #0x58]         /* segment_offset */
    add     r3, r8
    movs    r1, #0
.Lread_comp:
    cmp     r1, r2
    bhs     .Lcomp_done
    ldr     r0, [r3, #0x10]         /* segmentInfo[i].compression */
    cmp     r0, #2
    ite     eq
    moveq   r0, #2
    movne   r0, #1
    strb    r0, [r4, r1]
    adds    r3, #0x20
    adds    r1, #1
    b       .Lread_comp

.Lcomp_done:
    /* Mark is_fself = 1 */
    movs    r0, #1
    str.w   r0, [r9, #0x190]

    /* Zero auth->module (0x90 bytes at r6 + 0x98) */
    add.w   r0, r6, #0x98
    movs    r1, #0
    movs    r2, #0x90
.Lzero_mod:
    str     r1, [r0], #4
    subs    r2, #4
    bne     .Lzero_mod

    /* Copy 8-byte programAuthorityId from header + appinfo_offset */
    ldr.w   r0, [r8, #0x38]         /* appinfo_offset */
    add     r0, r8
    ldr     r1, [r0, #0]            /* authId lo */
    ldr     r2, [r0, #4]            /* authId hi */
    str.w   r1, [r6, #0x98]
    str.w   r2, [r6, #0x9C]

    /* Pick capability (+0x10) and attribute (+0x30) template */
    ldr     r0, [r6, #4]            /* auth->selfType */
    tst     r0, #0xF
    bne     .Luser_fself

    /* Kernel fSELF capability/attribute template */
    adr.w   r4, .Lkernel_cap
    adr.w   r5, .Lkernel_attr
    b       .Lcopy_caps

.Luser_fself:
    /*
     * Safe homebrew (vita-make-fself -s) uses authId 0x2f00000000000002 with
     * selfControlFlags=1 (Game). Normalize 0x2f00000000000002 -> 0x2f00000000000001
     * with Game capabilities (0x20) so appmgr accepts selfControlFlags and
     * sceSblACMgrIsGameProgram() returns 1.
     */
    ldr     r0, .Lauth_hi_2f
    cmp     r2, r0
    bne     .Luser_auth1
    cmp     r1, #2
    bne     .Luser_auth1
    movs    r1, #1
    str.w   r1, [r6, #0x98]

.Luser_auth1:
    adr.w   r4, .Ldev_attr_auth1
    adr.w   r5, .Ldev_cap_auth1_qa

.Lcopy_caps:
    /* Copy 32 bytes cap -> auth->module + 0x10 (r6 + 0xA8) */
    add.w   r0, r6, #0xA8
    movs    r3, #32
.Lcp1:
    ldr     r1, [r4], #4
    str     r1, [r0], #4
    subs    r3, #4
    bne     .Lcp1

    /* Copy 32 bytes attr -> auth->module + 0x30 (r6 + 0xC8) */
    add.w   r0, r6, #0xC8
    movs    r3, #32
.Lcp2:
    ldr     r1, [r5], #4
    str     r1, [r0], #4
    subs    r3, #4
    bne     .Lcp2

    /* If user fSELF has 0x280xxxxx authId (unsafe homebrew / system), grant System cap (0x40) */
    ldr     r0, [r6, #4]
    tst     r0, #0xF
    beq     .Ldone_fself
    ldr.w   r2, [r6, #0x9C]
    lsrs    r2, r2, #20
    movw    r0, #0x280
    cmp     r2, r0
    bne     .Ldone_fself
    movs    r0, #0x40               /* PERMISSION_SYSTEM (valid thread access level) */
    strb.w  r0, [r6, #0xA8]

.Ldone_fself:
    pop     {r4, r5}
    /* Jump to AuthHeader clean return 0 + canary check at 0x81000888 */
    b.w     authhdr_ret0

.Lreal_header:
    /* Replay displaced instructions at 0x810007e8..0x810007ef */
    mov     r0, r8
    mov     r1, sl
    bl      authmgr_v2p
    b.w     authhdr_cont

/* ============================================================================
 * 2. cave_setup_segment (entered from 0x81000972)
 *    Live regs: r4 = area, r5 = segment, r1 = 0, r2 = 0x50
 * ============================================================================ */
cave_setup_segment:
    ldr.w   r0, [r4, #0x190]
    cbz     r0, .Lreal_setup
    cmp     r5, #8
    bhs     .Lsetup_plain
    add.w   r3, r4, #0x194
    ldrb    r0, [r3, r5]
    pop     {r3, r4, r5, pc}
.Lsetup_plain:
    movs    r0, #1
    pop     {r3, r4, r5, pc}

.Lreal_setup:
    mov     r0, r4
    blx     authmgr_memset          /* ARM import stub at 0x81000e60 */
    b.w     setup_cont

/* ============================================================================
 * 3. cave_auth_segment (entered from 0x810009cc)
 *    Live regs: r5 = area, r6 = size, r8 = 0
 * ============================================================================ */
cave_auth_segment:
    ldr.w   r0, [r5, #0x190]
    cbz     r0, .Lreal_auth_seg
    movs    r0, #0
    pop     {r4, r5, r6, r7, r8, pc}

.Lreal_auth_seg:
    adds    r6, #63
    bic.w   r6, r6, #63
    b.w     authseg_cont

/* ============================================================================
 * 4. cave_auth_send (called via bl from 0x81000854 instead of authMgrSendPacketCore)
 *    Live regs from AuthHeader:
 *      r0 = r9 = AuthMgrAuthHeaderPacket *packet
 *      r1 = 0x190
 *      r2 = 1 (AUTHMGR_CMD_AUTH_HEADER)
 *      r6 = SelfAuthRequest *auth
 *      fp = rangeCount
 *    If F00D rejects a real signed user SELF with SCE_SBL_ERROR_AC_MODULE_TYPE
 *    (0x800F0B32, partition/mediaType mismatch — e.g. libshacccg.suprx loaded
 *    from ur0:data/), retry with canonical user mediaTypes.
 * ============================================================================ */
cave_auth_send:
    push    {r3, r4, r5, lr}        /* keep 8-byte SP alignment for AAPCS calls */
    ldr.w   r4, [r9, #0x174]        /* preserve rangesPA across F00D calls */
    bl      authmgr_send_packet_core
    ldr     r1, .Lerr_ac_module_type
    cmp     r0, r1
    bne     .Lsend_done

    /* Only retry user modules (auth->selfType & 0xF != 0) */
    ldr     r1, [r6, #4]
    tst     r1, #0xF
    beq     .Lsend_done

    movs    r5, #0
.Lretry_media:
    adr.w   r2, .Lfallback_media_types
    ldrb    r3, [r2, r5]
    cbz     r3, .Lretry_fail

    /* Skip candidate if it matches the original auth->mediaType */
    ldr.w   r1, [r6, #0x128]
    cmp     r3, r1
    beq     .Lretry_next

    /* Rebuild AuthMgrAuthHeaderPacket from caller's intact SelfAuthRequest (r6) */
    mov     r0, r9
    movs    r1, #0
    mov.w   r2, #0x190
    blx     authmgr_memset

    add.w   r0, r9, #0x40
    mov     r1, r6
    mov.w   r2, #0x130
    blx     authmgr_memcpy

    adr.w   r2, .Lfallback_media_types
    ldrb    r3, [r2, r5]
    str.w   r3, [r9, #0x168]        /* packet->auth.mediaType */
    strd    fp, r4, [r9, #0x170]    /* packet->rangeCount, packet->rangesPA */

    mov     r0, r9
    mov.w   r1, #0x190
    movs    r2, #1
    bl      authmgr_send_packet_core
    cmp     r0, #0
    bge     .Lsend_done

    ldr     r1, .Lerr_ac_module_type
    cmp     r0, r1
    bne     .Lsend_done

.Lretry_next:
    adds    r5, #1
    b       .Lretry_media

.Lretry_fail:
    ldr     r0, .Lerr_ac_module_type
.Lsend_done:
    pop     {r3, r4, r5, pc}

    .balign 4
.Lsce_magic:
    .word   0x00454353              /* "SCE\0" */
.Lauth_hi_2f:
    .word   0x2F000000
.Lerr_ac_module_type:
    .word   0x800F0B32              /* SCE_SBL_ERROR_AC_MODULE_TYPE */
.Lfallback_media_types:
    .byte   0x03                    /* vs0: (system/external modules) */
    .byte   0x17                    /* ux0:app (PSM runtime / app modules) */
    .byte   0x18                    /* ux0:patch */
    .byte   0x0C                    /* ux0: */
    .byte   0x00                    /* terminator */
    .balign 4

/* Kernel SELF auth capability/attribute templates */
.Lkernel_cap:
    .word   0x00000080, 0x00F000C0, 0x00000000, 0xFFFFFFFF
    .word   0x00000000, 0x00000000, 0x00000000, 0x00000000
.Lkernel_attr:
    .word   0x03800980, 0x00C30000, 0x09800000, 0x00000080
    .word   0x00000000, 0x00000000, 0x00000000, 0xFFFFFFFF

/* User/dev fSELF capability/attribute templates */
.Ldev_attr_auth1:
    .byte   0x20,0x00,0x00,0x00, 0x00,0x00,0x0F,0x00, 0x00,0x00,0x00,0x00, 0xFF,0xFF,0xFF,0xFF
    .byte   0x00,0x00,0x00,0x00, 0x00,0x00,0x00,0x00, 0x00,0x00,0x00,0x00, 0x00,0x00,0x00,0x00
.Ldev_cap_auth1_qa:
    .byte   0x60,0x07,0x40,0x06, 0x40,0x00,0x33,0x00, 0x66,0x02,0x00,0x75, 0x40,0x00,0x00,0x00
    .byte   0x00,0x00,0x00,0x00, 0x00,0x00,0x00,0x00, 0x00,0x00,0x00,0x00, 0xFF,0xFF,0xFF,0xFF
