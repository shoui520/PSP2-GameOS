/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * GameOS kernel save-state controller interface
 *
 * Copyright (C) 2026 shoui520
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <psp2kern/types.h>

typedef void (*GameosSaveStateToastCb)(const char *msg);

int  gameos_savestate_init(
	int                    ux0_is_sd2vita,
	uint32_t               active_profile,
	SceUID                 budget_kernel,
	SceUID                 budget_shell,
	SceUID                 budget_game,
	GameosSaveStateToastCb toast_cb);

void gameos_savestate_shutdown(void);

void gameos_savestate_set_active_game(SceUID pid, const char *target_path);

int  gameos_savestate_save(int slot, char *status_out, size_t status_sz);

void gameos_savestate_on_sysevent(int resume, int eventid);

int  gameos_savestate_is_busy(void);
