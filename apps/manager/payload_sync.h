/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * GameOS Manager firmware payload synchronization interface
 *
 * Copyright (C) 2026 shoui520
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

extern "C" {
#include "../../include/gameos_shared.h"
}

#define GAMEOS_MEMTEST_SELF_PATH	"ux0:app/GMOS00000/memtest.self"

typedef enum {
	SYNC_OK                  =  0,
	SYNC_ERR_NO_MEM          = -1,
	SYNC_ERR_IO              = -2,
	SYNC_ERR_NOT_INSTALLED   = -3,
	SYNC_ERR_LOADER_INACTIVE = -4,
	SYNC_ERR_TARGET_MISSING  = -5,
	SYNC_ERR_DELETE_FAILED   = -6,
	SYNC_ERR_BAD_PROFILE     = -7,
	SYNC_ERR_UNSUPPORTED_FW  = -8,
	SYNC_ERR_FW_MISMATCH     = -9,
} GameosSyncErr;

struct GameosFwInfo {
	uint32_t raw_fw;
	int      supported;
	char     fw_tag[16];
	char     data_subdir[16];
	char     source[24];
};

struct GameosLoaderStatus {
	int      stub_linked;
	int      status_ret;
	uint32_t loader_version;
};

struct GameosInstallResult {
	int  ok;
	int  copied_count;
	int  total_count;
	int  loader_copied;
	int  taihen_ret;
	int  taihen_hits;
	char fw_tag[16];
	char error_msg[192];
};

const wchar_t *gameos_profile_short_label(GameosProfile profile);
const wchar_t *gameos_profile_menu_label(GameosProfile profile);
const wchar_t *gameos_profile_full_label(GameosProfile profile);

void gameos_detect_real_fw(GameosFwInfo *out);
void gameos_query_loader_status(GameosLoaderStatus *out);
int  gameos_is_installed(void);
int  gameos_is_profile_installed(GameosProfile profile);
int  gameos_install(GameosInstallResult *out);
int  gameos_delete(char *err_buf, size_t err_sz);
int  gameos_prepare_boot(const char *self_path, GameosProfile profile, char *err_buf, size_t err_sz);
int  gameos_execute_boot(GameosProfile profile);
