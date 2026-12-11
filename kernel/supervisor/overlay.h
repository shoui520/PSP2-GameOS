/* SPDX-License-Identifier: GPL-3.0-or-later */

#pragma once

#include <stdint.h>
#include <psp2kern/display.h>
#include <psp2kern/types.h>

typedef struct GameosOverlayLog {
	int      avconfig_found;
	int      avconfig_display_on_ret;
	int      init_vol;
	int      avls_enabled;
	uint32_t init_brt;
	uint32_t max_brt;
	int      primary_head;
	int      display_hook_uid;
	int      buf_uid;
	int      thread_uid;
} GameosOverlayLog;

void           gameos_overlay_set_game_budget(SceUID budget_uid);
int            gameos_overlay_start(int is_12h_clock, GameosOverlayLog *out_log);
void           gameos_overlay_show_exiting(SceUID app_pid);
void           gameos_overlay_stop(void);
int            gameos_overlay_get_last_fb(SceDisplayFrameBuf *out_fb, int *out_primary_head);
const uint8_t *gameos_overlay_font_glyph(char ch);
