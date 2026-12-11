/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * GameOS Manager installed application scanner interface
 *
 * Copyright (C) 2026 shoui520
 */

#pragma once

#include <stdint.h>

enum {
	GAMEOS_MAX_APPS = 256,
};

struct GameosAppEntry {
	char title_id[16];
	char title_utf8[160];
	char eboot_path[128];
	char icon_path[128];
	int  is_valid;
};

/*
 * Fast pass over ux0:app/ (excludes PspEmu/PS1 and retail sce_pfs titles).
 * Populates title_id, placeholder title_utf8, and eboot_path sorted by title_id.
 */
int gameos_enumerate_app_dirs(GameosAppEntry *out_apps, int max_apps);

/*
 * Lazily resolves param.sfo title, native-Vita category, eboot presence, and
 * icon0.png path for a single enumerated entry. Returns 1 if valid, 0 otherwise.
 */
int gameos_resolve_app_meta(GameosAppEntry *entry);
