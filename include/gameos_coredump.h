/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * 3.60/3.65-CEX SceCoredump trigger structures and constants
 *
 * Copyright (C) 2026 shoui520
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <psp2kern/types.h>

/* 3.65-CEX SceCoredumpTriggerParam layout (52 bytes) */
typedef struct GameosCoredumpTriggerParam {
	SceSize     size;
	uint32_t    dump_level;
	uint32_t    trigger_data_type;
	SceSize     trigger_data_size;
	const void *trigger_data;
	SceSize     titleid_len;
	const char *titleid;
	SceSize     app_name_len;
	const char *app_name;
	int         app_version;
	int         trigger_reason;
	SceUID      crash_thid;
	uint32_t    trigger_flags;
} GameosCoredumpTriggerParam;

_Static_assert(sizeof(GameosCoredumpTriggerParam) == 52, "GameosCoredumpTriggerParam size");
_Static_assert(offsetof(GameosCoredumpTriggerParam, trigger_data) == 16, "trigger_data offset");
_Static_assert(offsetof(GameosCoredumpTriggerParam, app_version) == 36, "app_version offset");
_Static_assert(offsetof(GameosCoredumpTriggerParam, trigger_flags) == 48, "trigger_flags offset");

typedef int (*GameosCoredumpUpdateCb)(int task_id, SceUID pid, int progress);
typedef int (*GameosCoredumpFinishCb)(
	int task_id,
	SceUID pid,
	int result,
	const char *path,
	SceSize path_len,
	int finish_arg);

typedef int (*GameosCrashTriggerFn)(
	SceUID pid,
	GameosCoredumpUpdateCb update_cb,
	GameosCoredumpFinishCb finish_cb,
	const GameosCoredumpTriggerParam *param);

typedef int (*GameosCoredumpCancelFn)(int arg);
typedef int (*GameosCoredumpAddThreadFn)(void *thread_info);

enum {
	GAMEOS_STUBS_OK            =  0,
	GAMEOS_STUBS_ERR_NO_TARGET = -1,
};

/* exported by GameosStubs (GameosStubsForKernel) */
int gameosStubsRegisterCrashHandler(GameosCrashTriggerFn handler);

/* 3.65-CEX SceSysrootForDriver coredump callback setters (stubs_365.yml) */
void gameosSysrootSetCoredumpCancel(GameosCoredumpCancelFn callback);
void gameosSysrootSetCoredumpAddThread(GameosCoredumpAddThreadFn callback);
void gameosSysrootSetCoredumpTrigger(GameosCrashTriggerFn callback);
