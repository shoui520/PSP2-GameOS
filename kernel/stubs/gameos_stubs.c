// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Minimal kernel service stubs for shell-less GameOS operation
 *
 * Copyright (C) 2026 shoui520
 */

#include <stddef.h>
#include <stdint.h>
#include <psp2kern/kernel/cpu.h>
#include <psp2kern/kernel/modulemgr.h>

#include "../../include/gameos_365_api.h"
#include "../../include/gameos_coredump.h"
#include "../../include/gameos_shared.h"

enum {
	GAMEOS_STUBS_ERR_ENODEV        = (int)0x80010013,	/* SCE_ERROR_ERRNO_ENODEV */
	GAMEOS_STUBS_ERR_INVALID_ARG   = (int)0x80020005,	/* SCE_KERNEL_ERROR_INVALID_ARGUMENT */
	UDCD_STATUS_CABLE_DISCONNECTED = 0x0010,
	UDCD_DEVICE_INFO_SIZE          = 0x40,

	MODLIST_FLAGS_ALL              = 0xFF,
	MAX_KERNEL_MODS                = 96,
	GPU_PDE_COUNT                  = 1024,
	GPU_CTX_WALK_LIMIT             = 32,

	PAR_FAULT_BIT                  = 0x00000001u,
	PAR_SUPERSECTION_BIT           = 0x00000002u,
	PAR_SUPERSECTION_BASE_MASK     = 0xFF000000u,
	PAR_SUPERSECTION_OFF_MASK      = 0x00FFFFFFu,
	PAR_PAGE_BASE_MASK             = 0xFFFFF000u,
	PAR_PAGE_OFF_MASK              = 0x00000FFFu,
	DACR_ALL_CLIENT                = 0x55555555u,
};

/* 3.65-CEX SceGpuEs4 native page-table and per-process MMU context layouts */
typedef struct GameosGpuPageTable {
	uint32_t  reserved_head;
	void     *pool;
	uint32_t *entries;
	uint32_t  page_shift;		/* +0x0C: 12=4K .. 22=4M */
	uint32_t  entry_count;		/* +0x10: 1024 .. 1 */
	uint32_t  physical_address;
	uint32_t  reserved_tail;
} GameosGpuPageTable;

_Static_assert(sizeof(GameosGpuPageTable) == 0x1C, "GameosGpuPageTable size");

typedef struct GameosGpuMemoryContext {
	uint32_t                        pid;				/* +0x0000 */
	uint32_t                        pd_uid;				/* +0x0004 */
	uint32_t                       *page_directory;		/* +0x0008 */
	uint32_t                        pd_paddr;			/* +0x000C */
	uint32_t                        pool_uid;			/* +0x0010 */
	void                           *pool_heap;			/* +0x0014 */
	GameosGpuPageTable             *page_tables[GPU_PDE_COUNT];	/* +0x0018 */
	void                           *heaps;				/* +0x1018 */
	void                           *res_item;			/* +0x101C */
	struct GameosGpuMemoryContext  *next;				/* +0x1020 */
	int                             pls_uid;			/* +0x1024 */
} GameosGpuMemoryContext;

_Static_assert(offsetof(GameosGpuMemoryContext, page_tables) == 0x0018, "page_tables offset");
_Static_assert(offsetof(GameosGpuMemoryContext, next)        == 0x1020, "next offset");
_Static_assert(sizeof(GameosGpuMemoryContext)                == 0x1028, "GameosGpuMemoryContext size");

/* 3.65-CEX SceUdcdDeviceState (0x18 bytes) */
typedef struct GameosUdcdDeviceState {
	int unk_00;
	int state;
	int cable;
	int connection;
	int use_usb_charging;
	int unk_14;
} GameosUdcdDeviceState;

_Static_assert(sizeof(GameosUdcdDeviceState) == 0x18, "GameosUdcdDeviceState size");

static GameosCrashTriggerFn g_crash_handler = NULL;
static uintptr_t            g_gpu_es4_seg1  = 0;

static int streq_nostdlib(const char *a, const char *b)
{
	while (*a != '\0' && *a == *b) {
		a++;
		b++;
	}
	return *a == *b;
}

static void zero_bytes_nostdlib(void *dst, size_t len)
{
	volatile uint8_t *p = (volatile uint8_t *)dst;

	for (size_t i = 0; i < len; i++)
		p[i] = 0;
}

static uintptr_t resolve_gpu_es4_seg1(void)
{
	if (g_gpu_es4_seg1 != 0)
		return g_gpu_es4_seg1;

	SceUID  modids[MAX_KERNEL_MODS];
	SceSize num = MAX_KERNEL_MODS;

	if (gameosGetModuleList(SCE_KERNEL_PROCESS_ID, MODLIST_FLAGS_ALL, 1, modids, &num) < 0)
		return 0;

	for (SceSize i = 0; i < num; i++) {
		SceKernelModuleInfo mod_info;

		zero_bytes_nostdlib(&mod_info, sizeof(mod_info));
		mod_info.size = sizeof(mod_info);

		if (gameosGetModuleInfo(SCE_KERNEL_PROCESS_ID, modids[i], &mod_info) != 0)
			continue;

		if (streq_nostdlib(mod_info.module_name, "SceGpuEs4")) {
			g_gpu_es4_seg1 = (uintptr_t)mod_info.segments[1].vaddr;
			return g_gpu_es4_seg1;
		}
	}

	return 0;
}

uint32_t gameosRuntimeGetVersion(void)
{
	return GAMEOS_RUNTIME_VERSION;
}

/*
 * GameosRuntime::gameosRuntimeInspectMapping (0x474D5202)
 *
 * Queries the calling process's live ARMv7 hardware translation (ATS1CUR ->
 * PAR, reporting PA and PAR[1] 16 MiB Supersection status) and SceGpuEs4
 * SGX543 page directory entry (PDE flags, GpuPageTable->pageShift, entryCount).
 */
int gameosRuntimeInspectMapping(const void *va, GameosMappingInfo *user_out)
{
	uint32_t state;
	int      ret = GAMEOS_STUBS_OK;

	ENTER_SYSCALL(state);

	if (va == NULL || user_out == NULL) {
		ret = GAMEOS_STUBS_ERR_INVALID_ARG;
		goto out;
	}

	GameosMappingInfo info;
	zero_bytes_nostdlib(&info, sizeof(info));
	info.size = sizeof(info);

	/* Hardware ARMv7 user-read translation under IRQ mask + DACR_ALL_CLIENT */
	uint32_t cpsr;
	uint32_t dacr;
	uint32_t par;
	uint32_t all_client = DACR_ALL_CLIENT;
	__asm__ volatile(
		"mrs %0, cpsr\n\t"
		"cpsid i\n\t"
		"mrc p15, 0, %1, c3, c0, 0\n\t"
		"mcr p15, 0, %4, c3, c0, 0\n\t"
		"isb\n\t"
		"mcr p15, 0, %3, c7, c8, 2\n\t"
		"isb\n\t"
		"mrc p15, 0, %2, c7, c4, 0\n\t"
		"mcr p15, 0, %1, c3, c0, 0\n\t"
		"isb\n\t"
		"msr cpsr_c, %0\n\t"
		: "=&r"(cpsr), "=&r"(dacr), "=&r"(par)
		: "r"(va), "r"(all_client)
		: "memory"
	);

	info.cpu_par = par;
	if ((par & PAR_FAULT_BIT) == 0u) {
		uintptr_t vaddr = (uintptr_t)va;

		if ((par & PAR_SUPERSECTION_BIT) != 0u) {
			info.cpu_supersection = 1u;
			info.pa = (par & PAR_SUPERSECTION_BASE_MASK) |
			          (uint32_t)(vaddr & PAR_SUPERSECTION_OFF_MASK);
		} else {
			info.cpu_supersection = 0u;
			info.pa = (par & PAR_PAGE_BASE_MASK) |
			          (uint32_t)(vaddr & PAR_PAGE_OFF_MASK);
		}
	}

	/* Inspect calling process's SGX543 Page Directory Entry if SceGpuEs4 is live */
	uintptr_t gpu_seg1 = resolve_gpu_es4_seg1();
	if (gpu_seg1 != 0) {
		uint32_t cur_pid = (uint32_t)gameosGetProcessId();
		const GameosGpuMemoryContext *ctx =
			*(GameosGpuMemoryContext *const *)(gpu_seg1 + GAMEOS_GPU_ES4_PROC_CTX_LIST_OFF);

		for (int steps = 0; ctx != NULL && steps < GPU_CTX_WALK_LIMIT; steps++) {
			if (ctx->pid == cur_pid) {
				uint32_t pde_idx = ((uint32_t)(uintptr_t)va) >> 22;

				if (ctx->page_directory != NULL)
					info.gpu_pde = ctx->page_directory[pde_idx];

				const GameosGpuPageTable *pt = ctx->page_tables[pde_idx];
				if (pt != NULL) {
					info.gpu_page_shift = pt->page_shift;
					info.gpu_pt_entries = pt->entry_count;
				}
				break;
			}
			ctx = ctx->next;
		}
	}

	ret = gameosKernelCopyToUser(user_out, &info, sizeof(info));

out:
	EXIT_SYSCALL(state);
	return ret;
}

int gameos_stub_ret0(void)
{
	return GAMEOS_STUBS_OK;
}

int gameos_stub_enodev(void)
{
	return GAMEOS_STUBS_ERR_ENODEV;
}

/*
 * SceUdcd::sceUdcdGetDeviceState (0xFCD31220)
 *
 * Callers such as VitaShell pass an uninitialized SceUdcdDeviceState and read
 * state.cable without checking the return value. Zero the struct and populate
 * SCE_UDCD_STATUS_CABLE_DISCONNECTED before returning ENODEV.
 */
int stub_udcd_u_fcd31220(GameosUdcdDeviceState *user_state)
{
	static const GameosUdcdDeviceState k_disconnected = {
		.unk_00           = 0,
		.state            = 0,
		.cable            = UDCD_STATUS_CABLE_DISCONNECTED,
		.connection       = 0,
		.use_usb_charging = 0,
		.unk_14           = 0,
	};
	uint32_t state;

	ENTER_SYSCALL(state);
	if (user_state != NULL)
		gameosKernelCopyToUser(user_state, &k_disconnected, sizeof(k_disconnected));
	EXIT_SYSCALL(state);

	return GAMEOS_STUBS_ERR_ENODEV;
}

/*
 * SceUdcd::sceUdcdGetDeviceInfo (0x701C87CF)
 *
 * Clear the caller's 64-byte SceUdcdDeviceInfo buffer before returning ENODEV.
 */
int stub_udcd_u_701c87cf(void *user_info)
{
	static const uint8_t k_zero_info[UDCD_DEVICE_INFO_SIZE] = { 0 };
	uint32_t state;

	ENTER_SYSCALL(state);
	if (user_info != NULL)
		gameosKernelCopyToUser(user_info, k_zero_info, sizeof(k_zero_info));
	EXIT_SYSCALL(state);

	return GAMEOS_STUBS_ERR_ENODEV;
}

int gameosStubsRegisterCrashHandler(GameosCrashTriggerFn handler)
{
	g_crash_handler = handler;
	__sync_synchronize();
	return GAMEOS_STUBS_OK;
}

int stub_coredump_097aa37d(void)
{
	__sync_synchronize();
	return (g_crash_handler != NULL) ? 1 : 0;
}

int stub_coredump_340856f7(int arg)
{
	(void)arg;
	return GAMEOS_STUBS_OK;
}

static int stub_coredump_add_thread(void *thread_info)
{
	(void)thread_info;
	return GAMEOS_STUBS_OK;
}

int stub_coredump_a7d214a7(
	SceUID pid,
	GameosCoredumpUpdateCb update_cb,
	GameosCoredumpFinishCb finish_cb,
	const GameosCoredumpTriggerParam *param)
{
	__sync_synchronize();
	GameosCrashTriggerFn fn = g_crash_handler;
	if (!fn)
		return GAMEOS_STUBS_ERR_NO_TARGET;

	return fn(pid, update_cb, finish_cb, param);
}

#define STUB(name)        int name(void) __attribute__((alias("gameos_stub_ret0")))
#define STUB_ENODEV(name) int name(void) __attribute__((alias("gameos_stub_enodev")))

/* SceAudioInForDriver (0x60928c22) */
STUB(stub_audioin_005a2a31);
STUB(stub_audioin_197caa1b);
STUB(stub_audioin_3d164387);
STUB(stub_audioin_3ec79053);
STUB(stub_audioin_44a497f8);
STUB(stub_audioin_e4042f6f);

/* SceBtForDriver (0xd48ca62d) */
STUB(stub_bt_120ac1f7);
STUB(stub_bt_47f19727);
STUB(stub_bt_50710281);
STUB(stub_bt_5abb9a9d);
STUB(stub_bt_7689da3d);
STUB(stub_bt_8d47cabd);
STUB(stub_bt_c9c70056);
STUB(stub_bt_cae5a9f3);
STUB(stub_bt_cd7c0492);
STUB(stub_bt_da20dcc8);
STUB(stub_bt_e9936446);
STUB(stub_bt_ec5f8519);
STUB(stub_bt_f86d25e2);

/* SceCameraForDriver (0xbcbc1f4a) */
STUB(stub_camera_e81eade1);
STUB(stub_camera_eb1cc2ca);

/* SceCompatForDriver (0x7cfa62cd) */
STUB(stub_compat_6ebd9e01);

/* SceCoredumpForDriver (0xa351714a) -- 097AA37D, 340856F7, A7D214A7 implemented above */
STUB(stub_coredump_07185515);
STUB(stub_coredump_0c10313f);
STUB(stub_coredump_2964ad0a);
STUB(stub_coredump_65aa4991);
STUB(stub_coredump_7c8120c5);
STUB(stub_coredump_9336009b);
STUB(stub_coredump_95402bf3);
STUB(stub_coredump_ad070837);
STUB(stub_coredump_ae2c2793);
STUB(stub_coredump_c90f61af);
STUB(stub_coredump_df17420a);
STUB(stub_coredump_e1bcbe8f);
STUB(stub_coredump_fb7aebfe);

/* SceHidForDriver (0xb6000991) */
STUB(stub_hid_0b7d27cf);

/* SceAudioIn (0xf8dc61a3, user syscalls -> ENODEV) */
STUB_ENODEV(stub_audioin_u_08105392);
STUB_ENODEV(stub_audioin_u_0f34dd73);
STUB_ENODEV(stub_audioin_u_1dfe7698);
STUB_ENODEV(stub_audioin_u_2f940377);
STUB_ENODEV(stub_audioin_u_343e8251);
STUB_ENODEV(stub_audioin_u_39b50dc1);
STUB_ENODEV(stub_audioin_u_3a61b8c4);
STUB_ENODEV(stub_audioin_u_566ac433);
STUB_ENODEV(stub_audioin_u_638add2d);
STUB_ENODEV(stub_audioin_u_86118097);
STUB_ENODEV(stub_audioin_u_a0eb852f);
STUB_ENODEV(stub_audioin_u_c6962e84);

/* SceBt (0x9785db68, user syscalls -> ENODEV) */
STUB_ENODEV(stub_bt_u_01000531);
STUB_ENODEV(stub_bt_u_0dadd51a);
STUB_ENODEV(stub_bt_u_112a61ac);
STUB_ENODEV(stub_bt_u_12cd34cc);
STUB_ENODEV(stub_bt_u_18286fff);
STUB_ENODEV(stub_bt_u_1fba44de);
STUB_ENODEV(stub_bt_u_26bac23d);
STUB_ENODEV(stub_bt_u_26f68b2f);
STUB_ENODEV(stub_bt_u_2badf3a9);
STUB_ENODEV(stub_bt_u_32da3573);
STUB_ENODEV(stub_bt_u_3679d50f);
STUB_ENODEV(stub_bt_u_376de456);
STUB_ENODEV(stub_bt_u_3ce546c2);
STUB_ENODEV(stub_bt_u_3f353762);
STUB_ENODEV(stub_bt_u_469dd0da);
STUB_ENODEV(stub_bt_u_48a27f7e);
STUB_ENODEV(stub_bt_u_4e159a08);
STUB_ENODEV(stub_bt_u_5f9abeae);
STUB_ENODEV(stub_bt_u_605ef71f);
STUB_ENODEV(stub_bt_u_6fbd1e7e);
STUB_ENODEV(stub_bt_u_78855913);
STUB_ENODEV(stub_bt_u_80977a26);
STUB_ENODEV(stub_bt_u_847b87a3);
STUB_ENODEV(stub_bt_u_88b34b5b);
STUB_ENODEV(stub_bt_u_95614634);
STUB_ENODEV(stub_bt_u_9b1f2964);
STUB_ENODEV(stub_bt_u_9d619f35);
STUB_ENODEV(stub_bt_u_9f8724e7);
STUB_ENODEV(stub_bt_u_a23fb154);
STUB_ENODEV(stub_bt_u_a4fd7f9a);
STUB_ENODEV(stub_bt_u_a5cddb17);
STUB_ENODEV(stub_bt_u_a865a081);
STUB_ENODEV(stub_bt_u_acc959a0);
STUB_ENODEV(stub_bt_u_b0cd46a4);
STUB_ENODEV(stub_bt_u_b624cffc);
STUB_ENODEV(stub_bt_u_b6c9a094);
STUB_ENODEV(stub_bt_u_be01ace7);
STUB_ENODEV(stub_bt_u_c5c7003b);
STUB_ENODEV(stub_bt_u_ca304973);
STUB_ENODEV(stub_bt_u_caabaac8);
STUB_ENODEV(stub_bt_u_cbc4ff55);
STUB_ENODEV(stub_bt_u_cef8f261);
STUB_ENODEV(stub_bt_u_d924787e);
STUB_ENODEV(stub_bt_u_d9b65caa);
STUB_ENODEV(stub_bt_u_dd3947b9);
STUB_ENODEV(stub_bt_u_e15fa065);
STUB_ENODEV(stub_bt_u_e30602a4);
STUB_ENODEV(stub_bt_u_e423d1cc);
STUB_ENODEV(stub_bt_u_e4ea1e59);
STUB_ENODEV(stub_bt_u_ed78eec3);
STUB_ENODEV(stub_bt_u_f1c4d466);
STUB_ENODEV(stub_bt_u_f7756c1f);
STUB_ENODEV(stub_bt_u_fcda0ed1);
STUB_ENODEV(stub_bt_u_ff3c57eb);

/* SceCamera (0xda91b3ed, user syscalls -> ENODEV) */
STUB_ENODEV(stub_camera_u_04f34bee);
STUB_ENODEV(stub_camera_u_06a21bbb);
STUB_ENODEV(stub_camera_u_06d3816c);
STUB_ENODEV(stub_camera_u_06fb2900);
STUB_ENODEV(stub_camera_u_103a75b8);
STUB_ENODEV(stub_camera_u_1175f477);
STUB_ENODEV(stub_camera_u_12b6ff26);
STUB_ENODEV(stub_camera_u_1dd9c9ce);
STUB_ENODEV(stub_camera_u_274ef751);
STUB_ENODEV(stub_camera_u_2c36d6f3);
STUB_ENODEV(stub_camera_u_34ccaf85);
STUB_ENODEV(stub_camera_u_3a0dabbd);
STUB_ENODEV(stub_camera_u_3cf630a1);
STUB_ENODEV(stub_camera_u_3f26233e);
STUB_ENODEV(stub_camera_u_44f6043f);
STUB_ENODEV(stub_camera_u_4b5405c8);
STUB_ENODEV(stub_camera_u_4d4514ac);
STUB_ENODEV(stub_camera_u_4ebd5c68);
STUB_ENODEV(stub_camera_u_5fa5b1bb);
STUB_ENODEV(stub_camera_u_624f7653);
STUB_ENODEV(stub_camera_u_62aff0b8);
STUB_ENODEV(stub_camera_u_75c4300b);
STUB_ENODEV(stub_camera_u_79b5c2de);
STUB_ENODEV(stub_camera_u_7e8ef3b2);
STUB_ENODEV(stub_camera_u_85d5951d);
STUB_ENODEV(stub_camera_u_8b5e6147);
STUB_ENODEV(stub_camera_u_8dd1292b);
STUB_ENODEV(stub_camera_u_8fbe84be);
STUB_ENODEV(stub_camera_u_98d71588);
STUB_ENODEV(stub_camera_u_99b5fb62);
STUB_ENODEV(stub_camera_u_9fdacb99);
STUB_ENODEV(stub_camera_u_a462f801);
STUB_ENODEV(stub_camera_u_a8feae35);
STUB_ENODEV(stub_camera_u_aa72c3dc);
STUB_ENODEV(stub_camera_u_ae071044);
STUB_ENODEV(stub_camera_u_cd6e1cfc);
STUB_ENODEV(stub_camera_u_d1a5bb0b);
STUB_ENODEV(stub_camera_u_dbffa1da);
STUB_ENODEV(stub_camera_u_e2ac7bce);
STUB_ENODEV(stub_camera_u_e312958a);
STUB_ENODEV(stub_camera_u_e65cfe86);
STUB_ENODEV(stub_camera_u_e9d2cfb1);
STUB_ENODEV(stub_camera_u_f7464216);
STUB_ENODEV(stub_camera_u_f9b79556);
STUB_ENODEV(stub_camera_u_f9f7ca3d);
STUB_ENODEV(stub_camera_u_feb99acc);

/* SceCompat (0x0f35909d, user syscalls -> ENODEV) */
STUB_ENODEV(stub_compat_u_0cde9ec5);
STUB_ENODEV(stub_compat_u_138006a8);
STUB_ENODEV(stub_compat_u_176b2906);
STUB_ENODEV(stub_compat_u_1cd51530);
STUB_ENODEV(stub_compat_u_2306ffed);
STUB_ENODEV(stub_compat_u_324112ca);
STUB_ENODEV(stub_compat_u_32ba3dcf);
STUB_ENODEV(stub_compat_u_456226dd);
STUB_ENODEV(stub_compat_u_6777390e);
STUB_ENODEV(stub_compat_u_714f7ed6);
STUB_ENODEV(stub_compat_u_73aa4871);
STUB_ENODEV(stub_compat_u_7dcfbcce);
STUB_ENODEV(stub_compat_u_8176c238);
STUB_ENODEV(stub_compat_u_8a44206f);
STUB_ENODEV(stub_compat_u_8ca1632d);
STUB_ENODEV(stub_compat_u_94aaa245);
STUB_ENODEV(stub_compat_u_96fc2a87);
STUB_ENODEV(stub_compat_u_99f13e04);
STUB_ENODEV(stub_compat_u_a073ebee);
STUB_ENODEV(stub_compat_u_a5039ffa);
STUB_ENODEV(stub_compat_u_b113dcc0);
STUB_ENODEV(stub_compat_u_bc0e2b4c);
STUB_ENODEV(stub_compat_u_bd177787);
STUB_ENODEV(stub_compat_u_c1e14cf5);
STUB_ENODEV(stub_compat_u_cbe73ebe);
STUB_ENODEV(stub_compat_u_cc02a9ff);
STUB_ENODEV(stub_compat_u_d2e3370e);
STUB_ENODEV(stub_compat_u_d6aa36dd);
STUB_ENODEV(stub_compat_u_d8b69f23);
STUB_ENODEV(stub_compat_u_dc9ee33a);
STUB_ENODEV(stub_compat_u_dd30239e);
STUB_ENODEV(stub_compat_u_e97c1b5f);
STUB_ENODEV(stub_compat_u_ef929397);
STUB_ENODEV(stub_compat_u_fce2422f);

/* SceHid (0xe23fad62, user syscalls -> ENODEV) */
STUB_ENODEV(stub_hid_u_0d964502);
STUB_ENODEV(stub_hid_u_160b334a);
STUB_ENODEV(stub_hid_u_1c740a7a);
STUB_ENODEV(stub_hid_u_1e9b25e0);
STUB_ENODEV(stub_hid_u_224a8ad8);
STUB_ENODEV(stub_hid_u_2a0d2f54);
STUB_ENODEV(stub_hid_u_34bdface);
STUB_ENODEV(stub_hid_u_3e005e5b);
STUB_ENODEV(stub_hid_u_55f64676);
STUB_ENODEV(stub_hid_u_5d727742);
STUB_ENODEV(stub_hid_u_5d836bc5);
STUB_ENODEV(stub_hid_u_67c01c34);
STUB_ENODEV(stub_hid_u_743a066f);
STUB_ENODEV(stub_hid_u_792c1505);
STUB_ENODEV(stub_hid_u_7e52acf1);
STUB_ENODEV(stub_hid_u_8068d61e);
STUB_ENODEV(stub_hid_u_83b7b1d5);
STUB_ENODEV(stub_hid_u_90c5cb0a);
STUB_ENODEV(stub_hid_u_91f5d4be);
STUB_ENODEV(stub_hid_u_983af9e8);
STUB_ENODEV(stub_hid_u_ac591b15);
STUB_ENODEV(stub_hid_u_b9e89914);
STUB_ENODEV(stub_hid_u_bdecbdc0);
STUB_ENODEV(stub_hid_u_be5992ca);
STUB_ENODEV(stub_hid_u_c54bddb1);
STUB_ENODEV(stub_hid_u_c9e35b47);
STUB_ENODEV(stub_hid_u_cda9d24c);
STUB_ENODEV(stub_hid_u_f73c5fba);

/* SceMtpIf (0x5efa4138, user syscalls -> ENODEV) */
STUB_ENODEV(stub_mtpif_u_1624280e);
STUB_ENODEV(stub_mtpif_u_1e0156be);
STUB_ENODEV(stub_mtpif_u_315fde8e);
STUB_ENODEV(stub_mtpif_u_352f61b9);
STUB_ENODEV(stub_mtpif_u_468b6e3e);
STUB_ENODEV(stub_mtpif_u_695b0de4);
STUB_ENODEV(stub_mtpif_u_6edb6fb4);
STUB_ENODEV(stub_mtpif_u_80d1ca60);
STUB_ENODEV(stub_mtpif_u_87cc6686);
STUB_ENODEV(stub_mtpif_u_a9c97661);
STUB_ENODEV(stub_mtpif_u_c0cfa3bc);
STUB_ENODEV(stub_mtpif_u_c5327cac);
STUB_ENODEV(stub_mtpif_u_d3c974d9);
STUB_ENODEV(stub_mtpif_u_dd08ca01);
STUB_ENODEV(stub_mtpif_u_e3c33379);

/* SceUdcd (0xa84bde8a, user syscalls -> ENODEV) */
STUB_ENODEV(stub_udcd_u_59effaf1);
STUB_ENODEV(stub_udcd_u_99b3da5d);
STUB_ENODEV(stub_udcd_u_a7070093);
STUB_ENODEV(stub_udcd_u_c3fba889);
STUB_ENODEV(stub_udcd_u_f1a3690b);
STUB_ENODEV(stub_udcd_u_fcd876fb);

/* SceUsbServ (0xda3c0ef0, user syscalls -> ENODEV) */
STUB_ENODEV(stub_usbserv_u_154246a9);
STUB_ENODEV(stub_usbserv_u_b33aa2eb);

/* SceUsbstorVStor (0x17f294b9, user syscalls -> ENODEV) */
STUB_ENODEV(stub_usbstorvstor_u_0fd67059);
STUB_ENODEV(stub_usbstorvstor_u_14455c20);
STUB_ENODEV(stub_usbstorvstor_u_8c9f93ab);
STUB_ENODEV(stub_usbstorvstor_u_b606f1af);

/* SceWlan (0x22821ea3, user syscalls -> ENODEV) */
STUB_ENODEV(stub_wlan_u_18e6afb2);
STUB_ENODEV(stub_wlan_u_70af9bd6);
STUB_ENODEV(stub_wlan_u_826dc04f);
STUB_ENODEV(stub_wlan_u_aa2e46f6);
STUB_ENODEV(stub_wlan_u_dbe8aef2);

static volatile int g_stubs_started = 0;

int _start(SceSize args, void *argp) __attribute__((weak, alias("module_start")));

int module_start(SceSize args, void *argp)
{
	(void)args;
	(void)argp;

	/*
	 * Register coredump callbacks in SceSysroot (mirroring SceCoredump):
	 * without coredumpAddThread (0x9DCD0894), SceSysrootForDriver_DABD4A47
	 * returns -ENOENT inside threadMgrExcpHandlerCfunc_3 and skips
	 * SceAppMgr's processDebugSuspendHook (_sceAppMgrAbort).
	 */
	gameosSysrootSetCoredumpTrigger(stub_coredump_a7d214a7);
	gameosSysrootSetCoredumpCancel(stub_coredump_340856f7);
	gameosSysrootSetCoredumpAddThread(stub_coredump_add_thread);

	g_stubs_started = 1;
	return SCE_KERNEL_START_SUCCESS;
}

int module_stop(SceSize args, void *argp)
{
	(void)args;
	(void)argp;

	gameosSysrootSetCoredumpTrigger(NULL);
	gameosSysrootSetCoredumpCancel(NULL);
	gameosSysrootSetCoredumpAddThread(NULL);

	return SCE_KERNEL_STOP_SUCCESS;
}
