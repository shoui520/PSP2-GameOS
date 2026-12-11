/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * GameOS Booter SDK public header
 *
 * Copyright (C) 2026 shoui520
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef GAMEOS_PROFILE_DEFINED
#define GAMEOS_PROFILE_DEFINED

/*
 * GameOS boot profiles: 2-bit selection of the 26 MiB Venezia PhyCont
 * reservation and the SceNetPs networking stack.
 */
typedef enum GameosProfile {
	GAMEOS_PROFILE_DEFAULT         = 0,	/* 482 MiB Main,  1 MiB PhyCont, 24 MiB KD */
	GAMEOS_PROFILE_VENEZIA         = 1,	/* 457 MiB Main, 26 MiB PhyCont, 24 MiB KD */
	GAMEOS_PROFILE_NETWORK         = 2,	/* 480 MiB Main,  1 MiB PhyCont, 26 MiB KD, SceNetPs */
	GAMEOS_PROFILE_VENEZIA_NETWORK = 3,	/* 455 MiB Main, 26 MiB PhyCont, 26 MiB KD, SceNetPs */
	GAMEOS_PROFILE_COUNT           = 4,
} GameosProfile;

#endif /* GAMEOS_PROFILE_DEFINED */

/* SDK return codes (positive = already in GameOS, 0 = ok, negative = error) */
typedef enum GameosSdkErr {
	GAMEOS_SDK_ALREADY_IN_GAMEOS   =   1,	/* Caller is already running inside GameOS */
	GAMEOS_SDK_OK                  =   0,	/* Operation succeeded */
	GAMEOS_SDK_ERR_INVALID_ARG     =  -1,	/* Null pointer, empty path, or invalid struct size */
	GAMEOS_SDK_ERR_BAD_PROFILE     =  -2,	/* Profile value outside 0 .. GAMEOS_PROFILE_COUNT - 1 */
	GAMEOS_SDK_ERR_NOT_INSTALLED   =  -3,	/* Required ur0:gameos/ payloads are missing */
	GAMEOS_SDK_ERR_LOADER_INACTIVE =  -4,	/* ur0:tai/gameos_loader.skprx is not loaded */
	GAMEOS_SDK_ERR_TITLE_ID        =  -5,	/* Caller Title ID could not be resolved via SceAppMgr */
	GAMEOS_SDK_ERR_CFG_WRITE       =  -6,	/* Failed to write or sync ur0:gameos/boot.cfg */
	GAMEOS_SDK_ERR_BOOT_FAILED     =  -7,	/* gameosLoaderBoot() syscall returned an error */
	GAMEOS_SDK_ERR_CANCELED        =  -8,	/* User declined or canceled the confirmation dialog */
	GAMEOS_SDK_ERR_DIALOG_FAILED   =  -9,	/* Transient SceGxm or SceMsgDialog setup failed */
	GAMEOS_SDK_ERR_LOADER_OUTDATED = -10,	/* SAFE caller requires gameos_loader.skprx >= v1.1 */
} GameosSdkErr;

/* Detailed GameOS installation and loader readiness states */
typedef enum GameosSdkInstallStatus {
	GAMEOS_SDK_STATUS_READY           = 0,	/* Profile payloads and kernel loader are ready */
	GAMEOS_SDK_STATUS_IN_GAMEOS       = 1,	/* Already executing inside GameOS */
	GAMEOS_SDK_STATUS_NOT_INSTALLED   = 2,	/* Required ur0:gameos/ payloads are missing */
	GAMEOS_SDK_STATUS_LOADER_INACTIVE = 3,	/* ur0:tai/gameos_loader.skprx is not active */
	GAMEOS_SDK_STATUS_BAD_PROFILE     = 4,	/* Invalid GameosProfile argument */
	GAMEOS_SDK_STATUS_LOADER_OUTDATED = 5,	/* Installed gameos_loader.skprx predates SAFE support */
} GameosSdkInstallStatus;

/* Bitflags for GameosSdkBootOptions::flags */
typedef enum GameosSdkBootFlags {
	GAMEOS_SDK_BOOT_FLAG_NONE      = 0u,
	GAMEOS_SDK_BOOT_FLAG_NO_DIALOG = 1u << 0,	/* Suppress stock-OS SceCommonDialog prompts */
} GameosSdkBootFlags;

/* Optional per-frame presentation hook for apps with an active SceGxm/VitaGL loop */
typedef void (*GameosSdkDialogPresentFn)(void *userdata);

/* Configuration block passed to gameosSdkBootEx() */
typedef struct GameosSdkBootOptions {
	uint32_t                 size;				/* Must equal sizeof(GameosSdkBootOptions) */
	GameosProfile            profile;			/* Target GameOS memory/driver profile */
	const char              *self_path;			/* NULL -> ux0:app/<TITLEID>/eboot.bin */
	const char              *game_name;			/* NULL -> resolved from SceAppMgr TITLE */
	uint32_t                 flags;				/* Bitwise OR of GameosSdkBootFlags */
	GameosSdkDialogPresentFn present_cb;		/* NULL -> SDK manages transient SceGxm presenter */
	void                    *present_userdata;	/* Opaque pointer forwarded to present_cb */
} GameosSdkBootOptions;

/* Static metadata describing a GameOS profile */
typedef struct GameosSdkProfileInfo {
	GameosProfile profile;
	const char   *name;
	const char   *short_name;
	const char   *nsbl_path;
	const char   *bundle_path;
	const char   *config_path;
	uint32_t      main_mib;
	uint32_t      phycont_mib;
	uint32_t      kd_mib;
	uint32_t      cdram_mib;
	int           has_venezia;
	int           has_network;
} GameosSdkProfileInfo;

/* Zero-initializes a GameosSdkBootOptions struct and sets size + profile. */
static inline void gameosSdkBootOptionsInit(
	GameosSdkBootOptions *opt,
	GameosProfile profile)
{
	if (!opt)
		return;

	memset(opt, 0, sizeof(*opt));
	opt->size    = (uint32_t)sizeof(*opt);
	opt->profile = profile;
}

/* Returns 1 when executing inside GameOS, 0 on stock Vita OS. */
int      gameosSdkIsGameOS(void);

/* Alias of gameosSdkIsGameOS(). */
int      gameosSdkIsRunningInGameOS(void);

/* Returns the GameOS runtime version inside GameOS, or 0 on stock Vita OS. */
uint32_t gameosSdkGetRuntimeVersion(void);

/* Returns 1 when gameos_loader.skprx is loaded on stock Vita OS, 0 otherwise. */
int      gameosSdkIsLoaderActive(uint32_t *out_version);

/* Populates metadata for profile; returns GAMEOS_SDK_OK or negative error. */
int      gameosSdkGetProfileInfo(GameosProfile profile, GameosSdkProfileInfo *out);

/* Returns 1 if all ur0:gameos/ payload files required by profile exist. */
int      gameosSdkIsProfileInstalled(GameosProfile profile);

/* Returns 1 if the default GameOS profile payload is installed in ur0:gameos/. */
int      gameosSdkIsInstalled(void);

/* Checks GameOS installation and kernel-loader readiness for profile. */
GameosSdkInstallStatus gameosSdkCheckInstallStatus(GameosProfile profile);

/*
 * Configurable GameOS Booter entry point.
 *
 * Inside GameOS: returns GAMEOS_SDK_ALREADY_IN_GAMEOS (1) immediately without
 * ever invoking SceCommonDialog or SceGxm.
 *
 * On stock Vita OS (unless GAMEOS_SDK_BOOT_FLAG_NO_DIALOG is set): verifies
 * installation status, displays a stock-OS SceMsgDialog if GameOS is missing
 * or inactive/outdated, and displays a Yes/No confirmation prompt before
 * writing ur0:gameos/boot.cfg and triggering the warm-reset into GameOS.
 */
int      gameosSdkBootEx(const GameosSdkBootOptions *opt);

/*
 * Convenience wrapper around gameosSdkBootEx() for an explicit SELF path.
 * Returns GAMEOS_SDK_ALREADY_IN_GAMEOS (1) when already inside GameOS.
 */
int      gameosSdkBootPath(const char *self_path, GameosProfile profile);

/*
 * Convenience wrapper around gameosSdkBootEx() that resolves the caller's
 * ux0:app/<TITLEID>/eboot.bin path and display title via SceAppMgr.
 * Returns GAMEOS_SDK_ALREADY_IN_GAMEOS (1) when already inside GameOS.
 */
int      gameosSdkBootSelf(GameosProfile profile);

#ifdef __cplusplus
}
#endif
