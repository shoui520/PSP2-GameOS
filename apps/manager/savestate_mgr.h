/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * GameOS Manager save-state management interface
 *
 * Copyright (C) 2026 shoui520
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

extern "C" {
#include "../../include/gameos_savestate.h"
#include "../../include/gameos_shared.h"
}

#define GAMEOS_MAX_SAVESTATES	64

struct GameosSaveStateItem {
	GameosStateMeta meta;
	char            gsv_path[160];
	char            rel_path[GAMEOS_SS_PATH_MAX];
	char            meta_path[160];
	char            sav_path[GAMEOS_SS_PATH_MAX];
	char            save_dir[160];
	char            icon_path[160];
};

int gameos_scan_savestates(GameosSaveStateItem *out, int max_items);
int gameos_restore_savestate_savedata(const GameosSaveStateItem *item, char *err_buf, size_t err_sz);
int gameos_execute_load_state(const GameosSaveStateItem *item);
int gameos_delete_savestate(const GameosSaveStateItem *item);
