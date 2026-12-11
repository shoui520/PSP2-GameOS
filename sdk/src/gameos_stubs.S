/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Weak VitaSDK syscall stubs for GameosLoader (stock Enso) and GameosRuntime
 * (GameOS).
 *
 * Copyright (C) 2026 shoui520
 *
 * Each `.vitalink.fstubs.<Library>` entry is a 3-word descriptor consumed by
 * `vita-elf-create` when generating the Sony ELF (VELF) import table:
 *
 *   word 0 : (library_version << 16) | import_flags
 *   word 1 : 32-bit library NID
 *   word 2 : 32-bit function NID
 *
 * Setting `VITALINK_STUB_FLAG_WEAK` (SCE_MODULE_IMPORT_WEAK = 0x0008) lets the
 * executable load cleanly even when the exporting kernel module is absent.
 * At load time, SceKernelModulemgr overwrites resolved syscall stubs with an
 * ARM `MOVW r12, #syscall_num` sequence; unresolved weak stubs remain unpatched
 * and are detected by `is_syscall_stub_linked()` before any call is made.
 */

	.arch armv7a

/* VitaSDK `.vitalink.fstubs` header encoding */
	.equ VITALINK_STUB_VER_SHIFT,      16
	.equ VITALINK_STUB_VER_1,          (1 << VITALINK_STUB_VER_SHIFT)
	.equ VITALINK_STUB_FLAG_WEAK,      0x0008
	.equ VITALINK_STUB_ATTR_WEAK,      (VITALINK_STUB_VER_1 | VITALINK_STUB_FLAG_WEAK)
	.equ VITALINK_STUB_ALIGN_POW2,     4

/* Library NIDs */
	.equ NID_LIB_GAMEOS_LOADER,        0x914F6F80	/* boot/loader/gameos_loader.skprx */
	.equ NID_LIB_GAMEOS_RUNTIME,       0x474D5254	/* kernel/stubs/gameos_stubs.skprx ("GMRT") */

/* GameosLoader syscall function NIDs (generated from boot/loader/exports.yml) */
	.equ NID_FN_LOADER_BOOT,           0x65D37B4F
	.equ NID_FN_LOADER_GET_STATUS,     0xE9F99A09
	.equ NID_FN_LOADER_CHECK_PROFILE,  0x0001214A
	.equ NID_FN_LOADER_WRITE_BOOT_CFG, 0xD379386F

/* GameosRuntime syscall function NIDs (generated from kernel/stubs/exports.yml) */
	.equ NID_FN_RUNTIME_GET_VERSION,   0x474D5201

.macro DEFINE_WEAK_STUB sym, lib_nid, fn_nid
	.align VITALINK_STUB_ALIGN_POW2
	.global \sym
	.type \sym, %function
\sym:
	.word VITALINK_STUB_ATTR_WEAK
	.word \lib_nid
	.word \fn_nid
	.align VITALINK_STUB_ALIGN_POW2
.endm

/* Stock-OS warm-reset loader syscalls (ur0:tai/gameos_loader.skprx) */
	.section .vitalink.fstubs.GameosLoader, "ax", %progbits

	DEFINE_WEAK_STUB gameosLoaderBoot,         NID_LIB_GAMEOS_LOADER, NID_FN_LOADER_BOOT
	DEFINE_WEAK_STUB gameosLoaderGetStatus,    NID_LIB_GAMEOS_LOADER, NID_FN_LOADER_GET_STATUS
	DEFINE_WEAK_STUB gameosLoaderCheckProfile, NID_LIB_GAMEOS_LOADER, NID_FN_LOADER_CHECK_PROFILE
	DEFINE_WEAK_STUB gameosLoaderWriteBootCfg, NID_LIB_GAMEOS_LOADER, NID_FN_LOADER_WRITE_BOOT_CFG

/* GameOS runtime identification syscall (ur0:gameos/gameos_stubs.skprx) */
	.section .vitalink.fstubs.GameosRuntime, "ax", %progbits

	DEFINE_WEAK_STUB gameosRuntimeGetVersion,  NID_LIB_GAMEOS_RUNTIME, NID_FN_RUNTIME_GET_VERSION
