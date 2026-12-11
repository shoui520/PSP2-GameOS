// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * GameOS Manager PAF module entry point
 *
 * Copyright (C) 2026 shoui520
 */

#include <limits>
#include <psp2/appmgr.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/sysmodule.h>
#include <paf.h>

#ifndef SCE_SYSMODULE_INTERNAL_COMMON_GUI_DIALOG
#	define SCE_SYSMODULE_INTERNAL_COMMON_GUI_DIALOG ((SceSysmoduleInternalModuleId)0x8000000C)
#endif

enum {
	PAF_HEAP_SIZE     = 16 * 1024 * 1024,
	PAF_INIT_RSV0     = 60000,
	PAF_INIT_RSV1     = 0x40000,
	LOAD_RES_SENTINEL = (int)0xDEADBEEF,
};

extern "C" {

char    sceUserMainThreadName[]          = "GameOSManager";
int     sceUserMainThreadPriority        = 0x10000100;
int     sceUserMainThreadCpuAffinityMask = 0x70000;
SceSize sceUserMainThreadStackSize       = 0x8000;

typedef struct GameosScePafInit {
	SceSize global_heap_size;
	int     reserved0;
	int     reserved1;
	int     cdlg_mode;
	int     global_heap_alignment;
	int     global_heap_disable_assert_on_alloc_failure;
} GameosScePafInit;

void __cxa_pure_virtual(void)
{
	sceClibPrintf("[GameOS] pure virtual call\n");
	sceKernelExitProcess(-1);
}

} /* extern "C" */

/* C++14 sized delete shims (3.65-CEX ScePaf exports unsized operators) */
void operator delete(void *ptr, size_t)
{
	sce_paf_free(ptr);
}

void operator delete[](void *ptr, size_t)
{
	sce_paf_free(ptr);
}

int gameos_launcher_main(void);

extern "C" int module_start(SceSize args, void *argp) __attribute__((used));
extern "C" int _start(SceSize args, void *argp) __attribute__((weak, alias("module_start")));

extern "C" int module_start(SceSize args, void *argp)
{
	(void)args;
	(void)argp;

	sceAppMgrSetInfobarState(
		SCE_APPMGR_INFOBAR_VISIBILITY_VISIBLE,
		SCE_APPMGR_INFOBAR_COLOR_BLACK,
		SCE_APPMGR_INFOBAR_TRANSPARENCY_TRANSLUCENT);

	GameosScePafInit init_param = {
		.global_heap_size                            = PAF_HEAP_SIZE,
		.reserved0                                   = PAF_INIT_RSV0,
		.reserved1                                   = PAF_INIT_RSV1,
		.cdlg_mode                                   = 0,
		.global_heap_alignment                       = 0,
		.global_heap_disable_assert_on_alloc_failure = 0,
	};

	int load_res = LOAD_RES_SENTINEL;
	SceSysmoduleOpt opt = {
		.flags  = 0,
		.result = &load_res,
	};

	int res = sceSysmoduleLoadModuleInternalWithArg(
		SCE_SYSMODULE_INTERNAL_PAF, sizeof(init_param), &init_param, &opt);
	if ((res | load_res) != 0) {
		sceClibPrintf(
			"[GameOS] Failed to load SCE_SYSMODULE_INTERNAL_PAF (ret=0x%08x res=0x%08x)\n",
			res, load_res);
		sceKernelExitProcess(res ? res : load_res);
		return SCE_KERNEL_START_FAILED;
	}

	int dlg_res = sceSysmoduleLoadModuleInternal(SCE_SYSMODULE_INTERNAL_COMMON_GUI_DIALOG);
	if (dlg_res < 0)
		sceClibPrintf("[GameOS] Warning: COMMON_GUI_DIALOG load returned 0x%08x\n", dlg_res);

	int ret = gameos_launcher_main();
	sceKernelExitProcess(ret);
	return SCE_KERNEL_START_SUCCESS;
}
