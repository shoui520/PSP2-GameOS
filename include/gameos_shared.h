/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Shared ABI, firmware constants, and boot bundle structures for GameOS
 *
 * Copyright (C) 2026 shoui520
 */

#pragma once

#include <stdint.h>

/* 1 MiB physically aligned warm-reset staging buffer */
#define GAMEOS_BOOT_BUF_SIZE		0x00100000u

#define GAMEOS_OFF_TRAMPOLINE		0x00000000u
#define GAMEOS_OFF_L1_TABLE			0x00004000u
#define GAMEOS_OFF_MONITOR_STATE	0x00008000u
#define GAMEOS_OFF_RESUME_INFO		0x00008100u
#define GAMEOS_OFF_TRAMP_HDR		0x00008200u
#define GAMEOS_OFF_KBL_PARAM		0x00008400u
#define GAMEOS_OFF_NSBL				0x00010000u
#define GAMEOS_OFF_BUNDLE			0x00040000u

#define GAMEOS_MAX_NSBL_SIZE		0x00030000u
#define GAMEOS_MAX_BUNDLE_SIZE		0x000C0000u

/* physical targets inside NSKBL's 1:1 RWX window (0x51000000..0x51FFFFFF) */
#define GAMEOS_PA_KBL_PARAM			0x40200100u
#define GAMEOS_PA_NSBL				0x51000000u
#define GAMEOS_PA_HOOKS				0x51200000u
#define GAMEOS_PA_OVERLAY_TABLE		0x51204000u

typedef struct GameosPowerMonitorState {
	uint32_t size;				/* 0x68 */
	uint32_t powerModeArgument;
	uint32_t resumeInformation;
	uint32_t resumeEntry;		/* ARM entry, bit 0 = 0 */
	uint32_t cp15[14];
	uint32_t reserved[8];
} GameosPowerMonitorState;

/* read by trampoline.S at stage_pa + GAMEOS_OFF_TRAMP_HDR */
typedef struct GameosTrampolineHeader {
	uint32_t          nsbl_size;
	uint32_t          bundle_size;
	uint32_t          bundle_dst;
	volatile uint32_t go_flag;
	volatile uint32_t arrived[4];
} GameosTrampolineHeader;

/* in-RAM fSELF overlay table at GAMEOS_PA_OVERLAY_TABLE */
#define GAMEOS_OVERLAY_MAGIC		0x534F4D47u	/* "GMOS" */
#define GAMEOS_OVERLAY_MAX_FILES	12

typedef struct GameosOverlayEntry {
	char     path[48];
	uint32_t offset;			/* relative to GAMEOS_PA_OVERLAY_TABLE */
	uint32_t size;
} GameosOverlayEntry;

typedef struct GameosOverlayTable {
	uint32_t           magic;
	uint32_t           count;
	GameosOverlayEntry entries[GAMEOS_OVERLAY_MAX_FILES];
} GameosOverlayTable;

#define GAMEOS_BOOT_MODE_DEFAULT	1u
#define GAMEOS_RUNTIME_VERSION		0x00010000u

/* hardware MMU + SGX543 page-directory inspection result */
typedef struct GameosMappingInfo {
	uint32_t size;				/* sizeof(GameosMappingInfo) */
	uint32_t pa;				/* Cortex-A9 ATS1CUR physical address (0 on fault) */
	uint32_t cpu_par;			/* raw ARMv7 PAR register */
	uint32_t cpu_supersection;	/* 1 if PAR[1] (16 MiB Supersection), else 0 */
	uint32_t gpu_pde;			/* raw SGX543 PDE at pageDirectory[va >> 22] */
	uint32_t gpu_page_shift;	/* SGX543 GpuPageTable->pageShift (12=4K .. 22=4M) */
	uint32_t gpu_pt_entries;	/* SGX543 GpuPageTable->entryCount (1024 .. 1) */
	uint32_t reserved;
} GameosMappingInfo;

#ifdef __cplusplus
static_assert(sizeof(GameosMappingInfo) == 0x20, "GameosMappingInfo size");
#else
_Static_assert(sizeof(GameosMappingInfo) == 0x20, "GameosMappingInfo size");
#endif

#ifndef GAMEOS_PROFILE_DEFINED
#define GAMEOS_PROFILE_DEFINED

/* GameOS runtime profiles (2-bit combination of Venezia PhyCont + SceNetPs) */
typedef enum GameosProfile {
	GAMEOS_PROFILE_DEFAULT         = 0,	/* 482 MiB Main,  1 MiB PhyCont, 24 MiB KD */
	GAMEOS_PROFILE_VENEZIA         = 1,	/* 457 MiB Main, 26 MiB PhyCont, 24 MiB KD */
	GAMEOS_PROFILE_NETWORK         = 2,	/* 480 MiB Main,  1 MiB PhyCont, 26 MiB KD, SceNetPs */
	GAMEOS_PROFILE_VENEZIA_NETWORK = 3,	/* 455 MiB Main, 26 MiB PhyCont, 26 MiB KD, SceNetPs */
	GAMEOS_PROFILE_COUNT           = 4,
} GameosProfile;

#endif /* GAMEOS_PROFILE_DEFINED */

#define GAMEOS_DIR_PATH				"ur0:gameos"
#define GAMEOS_BOOT_CFG_PATH		"ur0:gameos/boot.cfg"
#define GAMEOS_FW_TARGET_PATH		"ur0:gameos/.fw_target"

/* real (unspoofed) CEX firmware identifiers */
#define GAMEOS_FW_UNKNOWN			0x00000000u
#define GAMEOS_FW_360				0x03600011u
#define GAMEOS_FW_365				0x03650011u

#define GAMEOS_NSBL_DEFAULT_PATH	"ur0:gameos/nsbl.bin"
#define GAMEOS_NSBL_NET_PATH		"ur0:gameos/nsbl_net.bin"

#define GAMEOS_BUNDLE_DEFAULT_PATH		"ur0:gameos/boot_bundle.bin"
#define GAMEOS_BUNDLE_VENEZIA_PATH		"ur0:gameos/boot_bundle_venezia.bin"
#define GAMEOS_BUNDLE_NET_PATH			"ur0:gameos/boot_bundle_net.bin"
#define GAMEOS_BUNDLE_VENEZIA_NET_PATH	"ur0:gameos/boot_bundle_venezia_net.bin"

typedef struct GameosBootRequest {
	uint32_t size;
	uint32_t mode;
	char     nsbl_path[128];
	char     bundle_path[128];
} GameosBootRequest;

typedef enum {
	GAMEOS_OK                  =  0,
	GAMEOS_ERR_NULL_REQ        = -0x10,
	GAMEOS_ERR_BAD_REQ_SIZE    = -0x11,
	GAMEOS_ERR_HOOK_INACTIVE   = -0x12,
	GAMEOS_ERR_STAGE_RANGE     = -0x13,
	GAMEOS_ERR_TRAMPOLINE_SIZE = -0x14,
	GAMEOS_ERR_NO_KBL_PARAM    = -0x15,
	GAMEOS_ERR_BAD_FILE_SIZE   = -0x16,
	GAMEOS_ERR_SHORT_READ      = -0x17,
	GAMEOS_ERR_BAD_PROFILE     = -0x18,
	GAMEOS_ERR_BAD_PATH        = -0x19,
	GAMEOS_ERR_CFG_WRITE       = -0x1A,
	GAMEOS_ERR_FW_MISMATCH     = -0x1B,
	GAMEOS_ERR_UNSUPPORTED_FW  = -0x1C,
} GameosLoaderErr;

/* syscalls exported by gameos_loader.skprx (stock OS) */
int gameosLoaderBoot(const GameosBootRequest *req);
int gameosLoaderGetStatus(uint32_t *out_version);
int gameosLoaderCheckProfile(uint32_t profile);
int gameosLoaderWriteBootCfg(const char *self_path);
int gameosLoaderGetRealFwVersion(uint32_t *out_fw);

/* syscall exported by gameos_stubs.skprx (active only inside GameOS) */
uint32_t gameosRuntimeGetVersion(void);
