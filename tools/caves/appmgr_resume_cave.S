/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * appmgr_resume_cave.S - Thumb-2 post-resume restoration cave for 3.60/3.65-CEX
 * bootimage/appmgr.elf.
 *
 * Copyright (C) 2026 shoui520
 *
 * Redirected from _sceAppMgrSystemResume (0x8100a87c: bl updateActiveAppState)
 * right after g_appmgrCore2Mutex has been unlocked. On entry, r9 holds
 * &g_appmgrMainMutex ([r9, #0] = mutex UID, [r9, #4] = owner TID).
 *
 * Without SceShell, _sceAppMgrSystemResume leaves g_appmgrPowerSaveMode = 1,
 * audio ports disabled, BGM disabled, display plane 0 unowned, and normal
 * foreground games frozen. Replays SceShell's exact post-resume restoration
 * sequence before tail-calling updateActiveAppState().
 */

    .syntax unified
    .arch armv7-a
    .thumb
    .section .text.cave, "ax", %progbits

    .global _cave_start
    .thumb_func
_cave_start:
    push    {r4, lr}

    /* 1. Lock g_appmgrMainMutex and re-enable audio ports */
    ldr     r0, [r9, #0]
    movs    r1, #1
    movs    r2, #0
    blx     appmgr_lock_mutex
    cmp     r0, #0
    bne.n   .Lskip_audio_unlock

    blx     appmgr_get_thread_id
    str     r0, [r9, #4]

    movs    r0, #0
    bl      appmgr_set_audio_ports_disabled

    mov.w   r3, #-1
    ldr     r0, [r9, #0]
    movs    r1, #1
    str     r3, [r9, #4]
    blx     appmgr_unlock_mutex

.Lskip_audio_unlock:
    /* 2. Re-enable BGM */
    movs    r0, #1
    bl      appmgr_set_bgm_enabled

    /* 3. Clear power-save mode (refreshes audio ports & device arbitration) */
    movs    r0, #0
    movs    r1, #0
    bl      appmgr_set_power_save_mode_internal

    /* 4. Restore display plane 0 ownership to the foreground game */
    bl      appmgr_device_refresh_display

    /* 5. Tail-call updateActiveAppState() to resume the foreground process */
    pop     {r4, lr}
    b.w     appmgr_update_active_app_state
