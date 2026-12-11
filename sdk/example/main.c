// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Minimal GameOS Booter example.
 *
 * Copyright (C) 2026 shoui520
 *
 * When launched from stock LiveArea, the application checks gameosSdkIsGameOS(),
 * validates GameOS installation status, presents the native stock-OS
 * SceCommonDialog confirmation prompt, and warm-boots itself into GameOS.
 * Inside GameOS, boot is skipped and normal application logic executes.
 */

#include <string.h>
#include <psp2/ctrl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>

#include "gameos_sdk.h"

enum {
	TARGET_PROFILE     = GAMEOS_PROFILE_DEFAULT,
	FRAME_POLL_MS      = 16,
	USEC_PER_MSEC      = 1000,
	POLL_INTERVAL_US   = FRAME_POLL_MS * USEC_PER_MSEC,

	CTRL_PORT_PRIMARY  = 0,
	CTRL_SAMPLE_COUNT  = 1,
	EXIT_STATUS_OK     = 0,
};

static const uint32_t EXIT_BUTTON_MASK = SCE_CTRL_START | SCE_CTRL_CROSS;

int main(void)
{
	if (!gameosSdkIsGameOS()) {
		/*
		 * On stock Vita OS, verifies GameOS installation status and prompts
		 * the user before warm-rebooting into GameOS. Does not return if
		 * confirmed; declines or missing installs fall through to stock OS.
		 */
		(void)gameosSdkBootSelf((GameosProfile)TARGET_PROFILE);
	}

	/* Application body: executes inside GameOS or stock-OS fallback */
	SceKernelFreeMemorySizeInfo mem;
	memset(&mem, 0, sizeof(mem));
	mem.size = (int)sizeof(mem);
	sceKernelGetFreeMemorySize(&mem);

	SceCtrlData pad;
	memset(&pad, 0, sizeof(pad));

	for (;;) {
		sceCtrlPeekBufferPositive(CTRL_PORT_PRIMARY, &pad, CTRL_SAMPLE_COUNT);
		if ((pad.buttons & EXIT_BUTTON_MASK) != 0u)
			break;

		sceKernelDelayThread(POLL_INTERVAL_US);
	}

	sceKernelExitProcess(EXIT_STATUS_OK);
	return EXIT_STATUS_OK;
}
