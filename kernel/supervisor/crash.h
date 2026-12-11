/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * GameOS kernel crash handler interface
 *
 * Copyright (C) 2026 shoui520
 */

#pragma once

#include <stddef.h>

void gameos_crash_init(void);
void gameos_crash_shutdown(void);
int  gameos_crash_is_pending(void);
void gameos_crash_handle(int ux0_ready, volatile int *exit_requested_flag);
void gameos_crash_format_summary(char *out, size_t out_sz);
