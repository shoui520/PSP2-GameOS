// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * GameOS kernel save-state preparation, trigger, and post-resume coherence
 *
 * Copyright (C) 2026 shoui520
 */

#include <stddef.h>
#include <stdint.h>
#include <psp2kern/io/devctl.h>
#include <psp2kern/io/dirent.h>
#include <psp2kern/io/fcntl.h>
#include <psp2kern/io/stat.h>
#include <psp2kern/kernel/modulemgr.h>
#include <psp2kern/kernel/sysclib.h>
#include <psp2kern/kernel/threadmgr.h>
#include <taihen.h>

#include "../../include/gameos_365_api.h"
#include "../../include/gameos_savestate.h"
#include "../../include/gameos_shared.h"
#include "../../build/savestate_bin.h"
#include "savestate.h"

/* SceSysconForDriver scratchpad write hook */
#define NID_LIB_SYSCON_DRIVER			0x60A35F64u
#define NID_SYSCON_WRITE_SCRATCHPAD		0xE26488B9u
#define SYSCON_SCRATCHPAD_SUSPEND_OFF	0x0Cu

/* L1 1 MiB Normal Non-Cacheable executable section attributes */
#define L1_DESC_NC_EXEC					0x00091402u
#define L1_IDX_COMPAT_0					0x1C0u
#define L1_IDX_COMPAT_1					0x1C1u
#define L1_IDX_COMPAT_RESUME			0x1F0u

/* SceIofilemgr offsets (seg0 differs between 3.60 & 3.65; seg1 identical) */
#ifdef GAMEOS_BUILD_FW_360
#define GAMEOS_BUILD_FW_ID				GAMEOS_FW_360
#define IOFILEMGR_CLEAR_NCACHE_OFF		0x05A39u
#define IOFILEMGR_INVAL_BUFF_OFF		0x126F9u
#else
#define GAMEOS_BUILD_FW_ID				GAMEOS_FW_365
#define IOFILEMGR_CLEAR_NCACHE_OFF		0x03A11u
#define IOFILEMGR_INVAL_BUFF_OFF		0x106D1u
#endif

#define IOFILEMGR_SEG1_NUM_VNODES		0x0024u
#define IOFILEMGR_SEG1_VNODES			0x19DCu
#define IOFILEMGR_SEG1_VNODE_SIZE		0x19E0u

/* SceExfatfs offsets (byte-for-byte identical on 3.60-CEX and 3.65-CEX) */
#define EXFATFS_UVFAT_MOUNT_OFF			0x07169u
#define EXFATFS_UVFAT_SEARCH_OFF		0x10E39u
#define EXFATFS_UVFAT_GET_PARENT_OFF	0x07A79u
#define EXFATFS_UVFAT_RELEASE_OFF		0x07AE9u
#define EXFATFS_CLEANUP_CACHE_OFF		0x02695u
#define EXFATFS_INVAL_CACHE_OFF			0x02191u
#define EXFATFS_FREE_FP_CACHE_OFF		0x07EBDu
#define EXFATFS_SFREE_OFF				0x068A5u
#define EXFATFS_UTF16_TO_UTF8_OFF		0x019E1u
#define EXFATFS_READ_MGMT_PATCH_OFF		0x140FEu
#define EXFATFS_SEG1_SHARED_RES_OFF		0x00080u
#define EXFATFS_THUMB_NOP_NOP			0xBF00BF00u
#define EXFATFS_MAX_FILESYSTEMS			14

/* Pre-allocation headroom and free-space safety margins */
#define PREALLOC_MARGIN_BYTES			(12u * 1024u * 1024u)
#define FREE_SPACE_GUARD_BYTES			(16u * 1024u * 1024u)
#define PREALLOC_ALIGN_MASK				0x0000FFFFu
#define COPY_CHUNK_BYTES				(32u * 1024u)
#define SAV_DIR_POOL_BYTES				(16u * 1024u)
#define SAV_MAX_REMOVE_DIRS				256u
#define SFO_MAX_BYTES					(16u * 1024u)
#define SFO_MAGIC						0x46535000u

#define KERNEL_ACCESS_LEVEL				0x80
#define KERNEL_FAT_MODE_RW_SYS			0x0006
#define KERNEL_FAT_MODE_RW_USER			0x0186
#define ERRNO_ENOENT					((int)0x80010002u)

#define INVALID_UID						(-1)
#define KERNEL_PID						0x10005

/* SceExfatfs internal structures (matching 3.60/3.65 exfatfs.skprx layout) */
typedef struct ExfatFileCache {
	void    *fnode;
	int      type;
	uint64_t position;
	void    *aligned_buf;
	void    *buf;
	int      cluster;
	int      cluster_index;
	int      unk_20;
	int      unk_24;
	uint64_t cache_index;
	int      cached_cluster;
	int      unk_34;
} ExfatFileCache;

typedef struct ExfatSearchFile {
	int  unk_00;
	int  unk_04;
	char path[0x208];
	char path2[0x208];
	int  unk_418;
	int  is_root;
} ExfatSearchFile;

/* Symbols referenced by savestate_resume.S */
extern void gameos_savestate_resume_trampoline(void);

uint32_t             g_ss_ori_resume_fn     = 0u;
GameosSaveStateArgs  g_ss_pargs;
uint32_t             g_ss_pargs_size        = sizeof(GameosSaveStateArgs);
const uint8_t       *g_ss_payload_ptr       = savestate_bin;
uint32_t             g_ss_payload_size      = 0u;
volatile uint32_t    g_ss_tramp_arrived[16] __attribute__((aligned(64))) = {0};
volatile uint32_t    g_ss_tramp_go[16]      __attribute__((aligned(64))) = {0};

/* Local module state */
static int                    g_initialized     = 0;
static int                    g_ux0_is_sd2vita  = 0;
static uint32_t               g_active_profile  = 0u;
static uint32_t               g_is_dolce        = 0u;
static uint32_t               g_hardware_info   = 0u;
static SceUID                 g_budget_kernel   = GAMEOS_BUDGET_KERNEL;
static SceUID                 g_budget_shell    = GAMEOS_BUDGET_SHELL;
static SceUID                 g_budget_game     = GAMEOS_BUDGET_GAME;
static SceUID                 g_active_pid      = INVALID_UID;
static char                   g_active_title_id[GAMEOS_SS_TITLEID_MAX];
static char                   g_active_savedata_tid[GAMEOS_SS_TITLEID_MAX];
static char                   g_active_title_name[GAMEOS_SS_TITLE_NAME_MAX];
static GameosSaveStateToastCb g_toast_cb        = NULL;
static volatile int           g_save_busy       = 0;

static SceUID                 g_syscon_hook     = INVALID_UID;
static tai_hook_ref_t         g_syscon_hook_ref = 0;
static SceUID                 g_exfat_inject    = INVALID_UID;

/* Pending metadata & savedata archive paths finalized after resume */
static GameosStateMeta        g_pending_meta;
static char                   g_pending_gsv_path[GAMEOS_SS_PATH_MAX + 16u];
static char                   g_pending_meta_path[GAMEOS_SS_PATH_MAX + 16u];
static char                   g_pending_sav_path[GAMEOS_SS_PATH_MAX + 16u];
static char                   g_pending_sav_tmp_path[GAMEOS_SS_PATH_MAX + 24u];
static char                   g_pending_legacy_save_dir[GAMEOS_SS_PATH_MAX + 24u];
static int                    g_pending_sav_has_tmp = 0;

/* Savedata archive diagnostics for ur0:gameos/savestate.log */
static int                    g_last_sav_rc         = 0;
static int                    g_last_sav_promote_rc = 0;
static uint32_t               g_last_sav_entries    = 0u;
static uint32_t               g_last_sav_bytes      = 0u;
static uint32_t               g_last_sav_flags      = 0u;

/* Resolved SceRtc, SceIofilemgr, and SceExfatfs pointers */
static uint8_t   *g_rtc_ctx               = NULL;
static uint32_t  *g_num_vnodes            = NULL;
static uintptr_t *g_vnodes                = NULL;
static uint32_t  *g_vnode_size            = NULL;
static uint8_t   *g_exfat_shared_res      = NULL;

static int  (*fn_clear_ncache)(void *nc, int unk)                                        = NULL;
static int  (*fn_invalidate_buff_cache)(void *file, void *vp)                            = NULL;
static int  (*fn_uvfat_mount)(void *res, const char *name, int mode, uint32_t *args)     = NULL;
static int  (*fn_uvfat_search)(void *res, void *file, void *fs, void *fn, void *pfn)     = NULL;
static void *(*fn_uvfat_get_parent)(void *res, void *fs, const char *path)               = NULL;
static int  (*fn_uvfat_release_fnode)(void *res, void *fnode)                            = NULL;
static int  (*fn_cleanup_cluster_cache)(void *drive)                                     = NULL;
static int  (*fn_inval_cluster_cache)(void *fnode)                                       = NULL;
static int  (*fn_free_fp_cache)(void *filep)                                             = NULL;
static int  (*fn_sfree)(void *p, int size)                                               = NULL;
static int  (*fn_utf16_to_utf8)(char *dst, int len, short *src)                          = NULL;

/* ============================================================================
 * Low-level MMU helpers (PA->VA scan, Compat SRAM 1:1 mapping, TTBR capture)
 * ============================================================================ */

static void *kernel_pa_to_va(uint32_t pa)
{
	uint32_t target_page = pa & 0xFFFFF000u;

	for (uint32_t page = 0; page < 0x100000u; page++) {
		uint32_t va = page << 12;
		uint32_t par;

		__asm__ volatile(
			"mcr p15, 0, %1, c7, c8, 0\n\t"
			"isb sy\n\t"
			"mrc p15, 0, %0, c7, c4, 0\n\t"
			: "=r"(par)
			: "r"(va)
			: "memory");

		if ((par & 1u) == 0u) {
			uint32_t mapped_page = (par & 2u)
				? ((par & 0xFF000000u) | (va & 0x00FFF000u))
				: (par & 0xFFFFF000u);
			if (mapped_page == target_page)
				return (void *)(uintptr_t)(va + (pa & 0xFFFu));
		}
	}

	return NULL;
}

static void map_compat_sram_1to1(void)
{
	uint32_t ttbcr;
	uint32_t ttbr0;

	__asm__ volatile(
		"mrc p15, 0, %0, c2, c0, 2\n\t"
		"mrc p15, 0, %1, c2, c0, 0\n\t"
		: "=r"(ttbcr), "=r"(ttbr0));

	uint32_t mask0 = 0xFFFFFFFFu << (14u - (ttbcr & 7u));
	uint32_t *ttb  = (uint32_t *)kernel_pa_to_va(ttbr0 & mask0);
	if (!ttb)
		return;

	ttb[L1_IDX_COMPAT_0]      = (L1_IDX_COMPAT_0      << 20) | L1_DESC_NC_EXEC;
	ttb[L1_IDX_COMPAT_1]      = (L1_IDX_COMPAT_1      << 20) | L1_DESC_NC_EXEC;
	ttb[L1_IDX_COMPAT_RESUME] = (L1_IDX_COMPAT_RESUME << 20) | L1_DESC_NC_EXEC;

	__asm__ volatile("dmb sy" ::: "memory");
	__asm__ volatile("mcr p15, 0, %0, c7, c14, 1" :: "r"(&ttb[L1_IDX_COMPAT_0])      : "memory");
	__asm__ volatile("mcr p15, 0, %0, c7, c14, 1" :: "r"(&ttb[L1_IDX_COMPAT_1])      : "memory");
	__asm__ volatile("mcr p15, 0, %0, c7, c14, 1" :: "r"(&ttb[L1_IDX_COMPAT_RESUME]) : "memory");
	__asm__ volatile(
		"dsb sy\n\t"
		"mcr p15, 0, %0, c8, c7, 0\n\t"
		"dsb sy\n\t"
		"isb sy\n\t"
		:: "r"(0u)
		: "memory");
}

static void capture_all_ttbrs(void)
{
	uint32_t ttbcr;
	uint32_t ttbr0;

	__asm__ volatile(
		"mrc p15, 0, %0, c2, c0, 2\n\t"
		"mrc p15, 0, %1, c2, c0, 0\n\t"
		: "=r"(ttbcr), "=r"(ttbr0));

	uint32_t mask0 = 0xFFFFFFFFu << (14u - (ttbcr & 7u));
	uint32_t mask1 = 0xFFFFFFFFu << 14u;
	uint32_t out_n = 0u;

	void *proc_cls = NULL;
	if (gameosKernelFindClassByName("SceUIDProcessClass", &proc_cls) >= 0 && proc_cls) {
		SceUID pids[GAMEOS_SS_MAX_PROCS];
		int count = 0;

		if (gameosGUIDGetUIDVectorByClass(proc_cls, 8, pids, GAMEOS_SS_MAX_PROCS, &count) >= 0) {
			if (count > (int)GAMEOS_SS_MAX_PROCS)
				count = (int)GAMEOS_SS_MAX_PROCS;

			for (int i = 0; i < count && out_n < GAMEOS_SS_MAX_PROCS - 1u; i++) {
				GameosKernelProcessContext *ctx = NULL;
				if (gameosKernelProcessGetContext(pids[i], &ctx) >= 0 && ctx) {
					uint32_t ttb1 = ctx->TTBR1 & mask1;
					int dup = 0;
					for (uint32_t k = 0; k < out_n; k++) {
						if (g_ss_pargs.ttbs[k] == ttb1) {
							dup = 1;
							break;
						}
					}
					if (!dup)
						g_ss_pargs.ttbs[out_n++] = ttb1;
				}
			}
		}
	}

	/* Explicitly ensure the launched game's TTBR1 is captured */
	if (g_active_pid >= 0 && out_n < GAMEOS_SS_MAX_PROCS - 1u) {
		GameosKernelProcessContext *ctx = NULL;
		if (gameosKernelProcessGetContext(g_active_pid, &ctx) >= 0 && ctx) {
			uint32_t ttb1 = ctx->TTBR1 & mask1;
			int dup = 0;
			for (uint32_t k = 0; k < out_n; k++) {
				if (g_ss_pargs.ttbs[k] == ttb1) {
					dup = 1;
					break;
				}
			}
			if (!dup)
				g_ss_pargs.ttbs[out_n++] = ttb1;
		}
	}

	g_ss_pargs.ttbs[out_n++] = ttbr0 & mask0;
	g_ss_pargs.ttbr_count    = out_n;
	g_ss_pargs.ttbcr_n       = ttbcr & 7u;
}

/* ============================================================================
 * Post-LOAD SceIofilemgr + SceExfatfs cache invalidation & remount
 * ============================================================================ */

static void exfat_invalidate_file_caches(void)
{
	uint32_t num   = *(uint32_t *)(g_exfat_shared_res + 0x295D5Cu);
	uint8_t *files = *(uint8_t **)(g_exfat_shared_res + 0x5CD0u);
	if (!files)
		return;

	for (uint32_t i = 0; i < num; i++) {
		ExfatFileCache *fp = (ExfatFileCache *)(files + 0x38u * i);
		if (fp->fnode) {
			fn_free_fp_cache(fp);
			fp->cluster        = -2;
			fp->cluster_index  = -1;
			fp->cache_index    = (uint64_t)-1;
			fp->cached_cluster = -2;
			fp->unk_34         = -1;
		}
	}
}

static int exfat_update_fnode(uint8_t *fnode)
{
	uint8_t *fs = *(uint8_t **)(fnode + 0x20Cu);
	if (!fs)
		return -1;

	uint8_t *drive = *(uint8_t **)(fs + 0xACu);
	if (!drive)
		return -1;

	int res = gameosKernelLockFastMutex(drive + 0x1E0u);
	if (res < 0)
		return res;

	static ExfatSearchFile sfile;
	static char utf8_tmp[0x104];

	memcpy(sfile.path, fnode, sizeof(sfile.path));
	fn_utf16_to_utf8(utf8_tmp, sizeof(utf8_tmp), (short *)sfile.path);

	sfile.is_root = (*(uint16_t *)(sfile.path + 0u) == '/' &&
	                 *(uint16_t *)(sfile.path + 2u) == '\0');

	void *fs_ptr = fs;
	void *parent = fn_uvfat_get_parent(g_exfat_shared_res, fs, sfile.path);
	res          = fn_uvfat_search(g_exfat_shared_res, &sfile, &fs_ptr, fnode, parent);
	fn_uvfat_release_fnode(g_exfat_shared_res, parent);

	fn_inval_cluster_cache(fnode);
	*(uint32_t *)(fnode + 0x280u) = (uint32_t)-2;
	*(uint32_t *)(fnode + 0x284u) = (uint32_t)-2;
	*(uint32_t *)(fnode + 0x288u) = 0u;
	*(uint32_t *)(fnode + 0x28Cu) = 0u;

	gameosKernelUnlockFastMutex(drive + 0x1E0u);
	return res;
}

static void exfat_update_all_fnodes(void)
{
	int num = *(int *)(g_exfat_shared_res + 0x295D54u);
	for (int i = 0; i < num; i++)
		exfat_update_fnode(g_exfat_shared_res + 0x5CD8u + (uint32_t)i * 0x290u);
}

static void vfs_invalidate_buff_caches(void)
{
	int num = (int)*g_num_vnodes;
	for (int i = 0; i < num; i++) {
		uint8_t *vp   = (uint8_t *)(*g_vnodes + (uintptr_t)(*g_vnode_size) * (uintptr_t)i);
		uint8_t *file = *(uint8_t **)(vp + 0x5Cu);
		if (file) {
			fn_invalidate_buff_cache(file, vp);
			*(uint32_t *)(file + 0x0Cu) = 8u;
		}
	}
}

static void vfs_update_vnodes(void)
{
	int num = (int)*g_num_vnodes;
	for (int i = 0; i < num; i++) {
		uint8_t *vp        = (uint8_t *)(*g_vnodes + (uintptr_t)(*g_vnode_size) * (uintptr_t)i);
		void    *node_data = *(void **)(vp + 0x48u);
		uint32_t ref_count = *(uint32_t *)(vp + 0x58u);
		uint8_t *fnode     = *(uint8_t **)(vp + 0x60u);

		if (!fnode || fnode != node_data)
			continue;

		int res = exfat_update_fnode(fnode);
		if (res < 0) {
			if (ref_count == 0u) {
				void *nc = *(void **)(vp + 0x70u);
				if (nc)
					fn_clear_ncache(nc, 0);
				gameosVopInactive(vp);
				gameosVfsFreeVnode(vp);
			}
		} else {
			*(uint64_t *)(vp + 0x80u) = *(uint64_t *)(fnode + 0x218u);
		}
	}
}

static void exfat_remount_filesystems(void)
{
	for (int i = 0; i < EXFATFS_MAX_FILESYSTEMS; i++) {
		uint8_t *fs          = g_exfat_shared_res + 0x430u * (uint32_t)i;
		uint32_t flags       = *(uint32_t *)(fs + 0xB0u);
		uint8_t *drive       = *(uint8_t **)(fs + 0xACu);
		void    *trash_fnode = *(void **)(fs + 0x114u);

		if (!drive)
			continue;

		if (gameosKernelLockFastMutex(drive + 0x1E0u) < 0)
			continue;

		const char *assign_name = *(const char **)(drive + 0xC0u);

		if (trash_fnode) {
			fn_uvfat_release_fnode(g_exfat_shared_res, trash_fnode);
			*(void **)(fs + 0x114u) = NULL;
		}

		fn_cleanup_cluster_cache(drive);

		void *mgmt_buf = *(void **)(fs + 0x12Cu);
		if (mgmt_buf) {
			fn_sfree(mgmt_buf, (int)(*(uint32_t *)(fs + 0x420u) + 0x200u));
			*(uint32_t *)(fs + 0x128u) = 0u;
			*(void **)(fs + 0x12Cu)    = NULL;
		}

		uint32_t mount_args[2] = { (uint32_t)(uintptr_t)drive, flags };
		fn_uvfat_mount(g_exfat_shared_res, assign_name, 1, mount_args);

		gameosKernelUnlockFastMutex(drive + 0x1E0u);
	}
}

static void refresh_filesystem_after_load(void)
{
	if (!g_exfat_shared_res || !g_num_vnodes || !g_vnodes || !g_vnode_size ||
	    !fn_clear_ncache || !fn_invalidate_buff_cache || !fn_uvfat_mount)
		return;

	vfs_invalidate_buff_caches();
	exfat_invalidate_file_caches();
	exfat_remount_filesystems();
	vfs_update_vnodes();
	exfat_update_all_fnodes();
}

/* ============================================================================
 * SceSysconForDriver_E26488B9 hook (intercept soft-reset resume context on SAVE)
 * ============================================================================ */

static int hook_syscon_write_scratchpad(uint32_t offset, const void *data, uint32_t size)
{
	if (g_ss_pargs.mode == GAMEOS_SS_MODE_SAVE &&
	    offset == SYSCON_SCRATCHPAD_SUSPEND_OFF &&
	    size == sizeof(uint32_t) &&
	    data != NULL) {
		uint32_t ctx_pa = *(const uint32_t *)data;
		if (ctx_pa != 0u) {
			GameosPowerMonitorState *ctx = (GameosPowerMonitorState *)kernel_pa_to_va(ctx_pa);
			if (ctx) {
				g_ss_ori_resume_fn = ctx->resumeEntry;
				ctx->resumeEntry   = (uint32_t)(uintptr_t)&gameos_savestate_resume_trampoline;
				gameosKernelDcacheCleanInvalidateRange(ctx, sizeof(*ctx));
			}
		}
	}

	return TAI_CONTINUE(int, g_syscon_hook_ref, offset, data, size);
}

/* ============================================================================
 * Kernel I/O helpers (param.sfo title, savedata backup, pre-allocation)
 * ============================================================================ */

static int find_foreground_title_id(char *out_tid, size_t out_sz)
{
	void *proc_cls = NULL;
	if (gameosKernelFindClassByName("SceUIDProcessClass", &proc_cls) < 0 || !proc_cls)
		return GAMEOS_SS_ERR_NO_GAME;

	SceUID pids[GAMEOS_SS_MAX_PROCS];
	int count = 0;
	if (gameosGUIDGetUIDVectorByClass(proc_cls, 8, pids, GAMEOS_SS_MAX_PROCS, &count) < 0)
		return GAMEOS_SS_ERR_NO_GAME;

	if (count > (int)GAMEOS_SS_MAX_PROCS)
		count = (int)GAMEOS_SS_MAX_PROCS;

	for (int i = 0; i < count; i++) {
		char tid[32];
		memset(tid, 0, sizeof(tid));

		if (gameosSysrootGetProcessTitleId(pids[i], tid, sizeof(tid)) < 0)
			continue;

		if (tid[0] == '\0' ||
		    strncmp(tid, "main", 4) == 0 ||
		    strncmp(tid, "NPXS", 4) == 0 ||
		    strncmp(tid, "Sce",  3) == 0)
			continue;

		snprintf(out_tid, out_sz, "%s", tid);
		return GAMEOS_SS_OK;
	}

	return GAMEOS_SS_ERR_NO_GAME;
}

static void read_sfo_metadata(
	const char *sfo_path,
	char       *out_tid,
	size_t      out_tid_sz,
	char       *out_savedata_tid,
	size_t      out_savedata_sz,
	char       *out_name,
	size_t      out_name_sz)
{
	SceUID fd = ksceIoOpen(sfo_path, SCE_O_RDONLY, 0);
	if (fd < 0)
		return;

	static uint8_t sfo_buf[SFO_MAX_BYTES];
	int rd = ksceIoRead(fd, sfo_buf, sizeof(sfo_buf));
	ksceIoClose(fd);

	if (rd < 20)
		return;

	uint32_t magic    = *(const uint32_t *)(sfo_buf + 0u);
	uint32_t key_off  = *(const uint32_t *)(sfo_buf + 8u);
	uint32_t data_off = *(const uint32_t *)(sfo_buf + 12u);
	uint32_t n_tables = *(const uint32_t *)(sfo_buf + 16u);

	if (magic != SFO_MAGIC || key_off >= (uint32_t)rd || data_off >= (uint32_t)rd)
		return;

	int got_full_title = 0;

	for (uint32_t i = 0; i < n_tables; i++) {
		uint32_t ent_off = 20u + i * 16u;
		if (ent_off + 16u > (uint32_t)rd)
			break;

		uint16_t k_rel = *(const uint16_t *)(sfo_buf + ent_off + 0u);
		uint32_t d_len = *(const uint32_t *)(sfo_buf + ent_off + 4u);
		uint32_t d_rel = *(const uint32_t *)(sfo_buf + ent_off + 12u);

		if (key_off + k_rel >= (uint32_t)rd || data_off + d_rel >= (uint32_t)rd)
			continue;

		const char *key   = (const char *)(sfo_buf + key_off + k_rel);
		uint32_t    avail = (uint32_t)rd - (data_off + d_rel);
		if (d_len > avail)
			d_len = avail;

		if (out_tid && out_tid_sz > 1u && strcmp(key, "TITLE_ID") == 0) {
			uint32_t n = (d_len >= out_tid_sz) ? (uint32_t)out_tid_sz - 1u : d_len;
			memcpy(out_tid, sfo_buf + data_off + d_rel, n);
			out_tid[n] = '\0';
		} else if (out_savedata_tid && out_savedata_sz > 1u &&
		           strcmp(key, "INSTALL_DIR_SAVEDATA") == 0) {
			uint32_t n = (d_len >= out_savedata_sz) ? (uint32_t)out_savedata_sz - 1u : d_len;
			memcpy(out_savedata_tid, sfo_buf + data_off + d_rel, n);
			out_savedata_tid[n] = '\0';
		} else if (out_name && out_name_sz > 1u &&
		           (strcmp(key, "TITLE") == 0 ||
		            (!got_full_title && strcmp(key, "STITLE") == 0))) {
			uint32_t n = (d_len >= out_name_sz) ? (uint32_t)out_name_sz - 1u : d_len;
			memcpy(out_name, sfo_buf + data_off + d_rel, n);
			out_name[n] = '\0';

			/* Replace embedded newlines with spaces for single-line UI display */
			for (uint32_t j = 0; j < n; j++) {
				if (out_name[j] == '\n' || out_name[j] == '\r')
					out_name[j] = ' ';
			}
			if (strcmp(key, "TITLE") == 0)
				got_full_title = 1;
		}
	}
}

static void extract_title_id_from_path(const char *target_path, char *out_tid, size_t out_sz)
{
	if (!target_path || !out_tid || out_sz < 2u)
		return;

	/* Match "<dev>:app/<TITLE_ID>/..." */
	const char *p = strstr(target_path, ":app/");
	if (p) {
		p += 5;
		const char *slash = strchr(p, '/');
		size_t len = slash ? (size_t)(slash - p) : strlen(p);
		if (len > 0u) {
			if (len >= out_sz)
				len = out_sz - 1u;
			memcpy(out_tid, p, len);
			out_tid[len] = '\0';
		}
	}
}

static void read_title_name_from_sfo(const char *title_id, char *out_name, size_t out_sz)
{
	snprintf(out_name, out_sz, "%s", title_id);

	char sfo_path[128];
	snprintf(sfo_path, sizeof(sfo_path), "ux0:app/%s/sce_sys/param.sfo", title_id);
	read_sfo_metadata(sfo_path, NULL, 0, NULL, 0, out_name, out_sz);
}

static uint32_t estimate_worst_case_state_bytes(void)
{
	SceUID budgets[3] = { g_budget_kernel, g_budget_shell, g_budget_game };
	uint32_t used_sum = 0u;

	for (int b = 0; b < 3; b++) {
		GameosBudgetInfo info;
		memset(&info, 0, sizeof(info));
		info.size = sizeof(info);

		if (gameosGetBudgetInfo(budgets[b], &info) != 0)
			continue;

		for (int p = 0; p < GAMEOS_BUDGET_PART_MAX; p++) {
			uint32_t psize = info.part[p].psize;
			uint32_t pfree = info.part[p].freeSize;
			if (psize > pfree)
				used_sum += (psize - pfree);
		}
	}

	uint32_t total = GAMEOS_SS_PREFIX_BYTES + used_sum + PREALLOC_MARGIN_BYTES;
	total = (total + PREALLOC_ALIGN_MASK) & ~PREALLOC_ALIGN_MASK;
	return total;
}

static uint32_t g_crc32_tbl[256];
static int      g_crc32_ready = 0;

static void crc32_init_table(void)
{
	if (g_crc32_ready)
		return;

	for (uint32_t i = 0u; i < 256u; i++) {
		uint32_t c = i;
		for (int b = 0; b < 8; b++)
			c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
		g_crc32_tbl[i] = c;
	}
	g_crc32_ready = 1;
}

static uint32_t crc32_update(uint32_t crc, const void *data, size_t len)
{
	const uint8_t *p = (const uint8_t *)data;
	for (size_t i = 0; i < len; i++)
		crc = g_crc32_tbl[(crc ^ p[i]) & 0xFFu] ^ (crc >> 8);
	return crc;
}

static void copy_sce_date(GameosSaveArchiveDate *dst, const SceDateTime *src)
{
	dst->year        = src->year;
	dst->month       = src->month;
	dst->day         = src->day;
	dst->hour        = src->hour;
	dst->minute      = src->minute;
	dst->second      = src->second;
	dst->microsecond = src->microsecond;
}

static int remove_file_force(const char *path)
{
	int ret = ksceIoRemove(path);
	if (ret < 0) {
		SceIoStat st;
		memset(&st, 0, sizeof(st));
		st.st_mode = KERNEL_FAT_MODE_RW_SYS;
		(void)ksceIoChstat(path, &st, SCE_CST_MODE);
		ret = ksceIoRemove(path);
	}
	return ret;
}

static int remove_dir_iterative(const char *root_path)
{
	static char     dir_pool[SAV_DIR_POOL_BYTES];
	static uint32_t dir_offs[SAV_MAX_REMOVE_DIRS];
	static SceIoDirent dent;
	static char     child_path[512];

	SceIoStat st;
	if (ksceIoGetstat(root_path, &st) < 0)
		return 0;

	if (!SCE_S_ISDIR(st.st_mode))
		return remove_file_force(root_path);

	size_t root_len = strlen(root_path);
	if (root_len == 0u || root_len + 1u > sizeof(dir_pool))
		return -1;

	memcpy(dir_pool, root_path, root_len + 1u);
	dir_offs[0] = 0u;
	uint32_t dir_count = 1u;
	uint32_t pool_used = (uint32_t)(root_len + 1u);

	/* Pass 1: BFS all subdirectories (1 open dir FD at a time) and remove files */
	for (uint32_t idx = 0u; idx < dir_count; idx++) {
		const char *cur = &dir_pool[dir_offs[idx]];
		SceUID dfd = ksceIoDopen(cur);
		if (dfd < 0)
			continue;

		for (;;) {
			memset(&dent, 0, sizeof(dent));
			int rd = ksceIoDread(dfd, &dent);
			if (rd <= 0)
				break;

			if (strcmp(dent.d_name, ".") == 0 || strcmp(dent.d_name, "..") == 0)
				continue;

			int n = snprintf(child_path, sizeof(child_path), "%s/%s", cur, dent.d_name);
			if (n <= 0 || (size_t)n >= sizeof(child_path))
				continue;

			if (SCE_S_ISDIR(dent.d_stat.st_mode)) {
				size_t clen = (size_t)n + 1u;
				if (dir_count < SAV_MAX_REMOVE_DIRS && pool_used + clen <= sizeof(dir_pool)) {
					dir_offs[dir_count++] = pool_used;
					memcpy(&dir_pool[pool_used], child_path, clen);
					pool_used += (uint32_t)clen;
				}
			} else {
				(void)remove_file_force(child_path);
			}
		}

		ksceIoDclose(dfd);
	}

	/* Pass 2: remove directories bottom-up */
	for (uint32_t i = dir_count; i > 0u; i--) {
		const char *dir = &dir_pool[dir_offs[i - 1u]];
		if (ksceIoRmdir(dir) < 0) {
			SceIoStat dst;
			memset(&dst, 0, sizeof(dst));
			dst.st_mode = KERNEL_FAT_MODE_RW_SYS;
			(void)ksceIoChstat(dir, &dst, SCE_CST_MODE);
			(void)ksceIoRmdir(dir);
		}
	}

	return 0;
}

static int strcasecmp_ascii(const char *a, const char *b)
{
	while (*a && *b) {
		unsigned char ca = (unsigned char)*a++;
		unsigned char cb = (unsigned char)*b++;
		if (ca >= 'A' && ca <= 'Z')
			ca = (unsigned char)(ca + ('a' - 'A'));
		if (cb >= 'A' && cb <= 'Z')
			cb = (unsigned char)(cb + ('a' - 'A'));
		if (ca != cb)
			return (int)ca - (int)cb;
	}
	return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

static int archive_write_all(
	SceUID      fd,
	const void *buf,
	size_t      len,
	uint32_t   *io_crc,
	uint64_t   *io_payload_bytes)
{
	const uint8_t *p = (const uint8_t *)buf;
	size_t left = len;

	while (left > 0u) {
		int wr = ksceIoWrite(fd, p, (SceSize)left);
		if (wr <= 0)
			return (wr < 0) ? wr : GAMEOS_SS_ERR_SAV_IO;
		*io_crc = crc32_update(*io_crc, p, (size_t)wr);
		*io_payload_bytes += (uint64_t)wr;
		p    += (size_t)wr;
		left -= (size_t)wr;
	}

	return 0;
}

/*
 * Pack ux0:user/00/savedata/<savedata_tid> into a single CRC32-verified binary
 * archive preserving exact Sony FAT st_mode/st_attr permissions and timestamps.
 * Uses a flat BFS path pool (1 open dir FD at a time, zero recursion).
 */
static int archive_savedata_kernel(
	const char *savedata_src,
	const char *sav_tmp_path,
	const char *savedata_tid,
	int        *out_wrote_archive)
{
	static char        dir_pool[SAV_DIR_POOL_BYTES];
	static uint8_t     copy_buf[COPY_CHUNK_BYTES];
	static SceIoDirent dent;
	static char        cur_src[512];
	static char        child_src[512];
	static char        child_rel[GAMEOS_SS_SAV_REL_MAX];

	*out_wrote_archive    = 0;
	g_last_sav_rc         = 0;
	g_last_sav_promote_rc = 0;
	g_last_sav_entries    = 0u;
	g_last_sav_bytes      = 0u;
	g_last_sav_flags      = 0u;

	crc32_init_table();
	ksceIoSync("ux0:", 0);

	SceIoStat root_st;
	memset(&root_st, 0, sizeof(root_st));
	int stat_ret = ksceIoGetstat(savedata_src, &root_st);
	if (stat_ret < 0) {
		if (stat_ret == ERRNO_ENOENT)
			return 0; /* title has no savedata directory yet */
		g_last_sav_rc = stat_ret;
		return stat_ret;
	}
	if (!SCE_S_ISDIR(root_st.st_mode))
		return 0;

	/* Open RDWR so seeking back to offset 0 to rewrite the finalized header is BuffCache-safe */
	SceUID afd = ksceIoOpen(sav_tmp_path, SCE_O_RDWR | SCE_O_CREAT | SCE_O_TRUNC,
	                        KERNEL_FAT_MODE_RW_USER);
	if (afd < 0) {
		g_last_sav_rc = afd;
		return afd;
	}

	GameosSaveArchiveHeader hdr;
	memset(&hdr, 0, sizeof(hdr));
	if (ksceIoWrite(afd, &hdr, sizeof(hdr)) != (int)sizeof(hdr)) {
		ksceIoClose(afd);
		ksceIoRemove(sav_tmp_path);
		g_last_sav_rc = GAMEOS_SS_ERR_SAV_IO;
		return GAMEOS_SS_ERR_SAV_IO;
	}

	/* Seed BFS queue with empty relative path "" representing savedata_src root */
	dir_pool[0] = '\0';
	uint32_t read_off  = 0u;
	uint32_t write_off = 1u;

	uint32_t crc           = 0xFFFFFFFFu;
	uint64_t payload_bytes = 0u;
	uint32_t entry_count   = 0u;
	uint32_t flags         = 0u;
	int      ret           = 0;

	while (read_off < write_off && ret == 0) {
		const char *cur_rel = &dir_pool[read_off];
		size_t cur_rel_len  = strlen(cur_rel);
		read_off += (uint32_t)(cur_rel_len + 1u);

		int sn = (cur_rel_len > 0u)
			? snprintf(cur_src, sizeof(cur_src), "%s/%s", savedata_src, cur_rel)
			: snprintf(cur_src, sizeof(cur_src), "%s", savedata_src);
		if (sn <= 0 || (size_t)sn >= sizeof(cur_src)) {
			ret = GAMEOS_SS_ERR_SAV_BAD_ENTRY;
			break;
		}

		SceUID dfd = ksceIoDopen(cur_src);
		if (dfd < 0) {
			ret = dfd;
			break;
		}

		for (;;) {
			memset(&dent, 0, sizeof(dent));
			int rd = ksceIoDread(dfd, &dent);
			if (rd < 0) {
				ret = rd;
				break;
			}
			if (rd == 0)
				break;

			if (strcmp(dent.d_name, ".") == 0 || strcmp(dent.d_name, "..") == 0)
				continue;

			int rn = (cur_rel_len > 0u)
				? snprintf(child_rel, sizeof(child_rel), "%s/%s", cur_rel, dent.d_name)
				: snprintf(child_rel, sizeof(child_rel), "%s", dent.d_name);
			if (rn <= 0 || (size_t)rn >= sizeof(child_rel)) {
				ret = GAMEOS_SS_ERR_SAV_BAD_ENTRY;
				break;
			}

			int cn = snprintf(child_src, sizeof(child_src), "%s/%s", cur_src, dent.d_name);
			if (cn <= 0 || (size_t)cn >= sizeof(child_src)) {
				ret = GAMEOS_SS_ERR_SAV_BAD_ENTRY;
				break;
			}

			if (strcasecmp_ascii(child_rel, "sce_sys") == 0)
				flags |= GAMEOS_SS_SAV_FLAG_HAS_SYS;
			else if (strcasecmp_ascii(child_rel, "sce_pfs/files.db") == 0)
				flags |= GAMEOS_SS_SAV_FLAG_HAS_PFS;

			GameosSaveArchiveEntry rec;
			memset(&rec, 0, sizeof(rec));
			rec.st_mode  = (uint32_t)dent.d_stat.st_mode;
			rec.st_attr  = (uint32_t)dent.d_stat.st_attr;
			rec.path_len = (uint32_t)rn;
			copy_sce_date(&rec.ctime, &dent.d_stat.st_ctime);
			copy_sce_date(&rec.atime, &dent.d_stat.st_atime);
			copy_sce_date(&rec.mtime, &dent.d_stat.st_mtime);

			if (SCE_S_ISDIR(dent.d_stat.st_mode)) {
				rec.is_dir    = 1u;
				rec.data_size = 0u;

				ret = archive_write_all(afd, &rec, sizeof(rec), &crc, &payload_bytes);
				if (ret == 0)
					ret = archive_write_all(afd, child_rel, (size_t)rn, &crc, &payload_bytes);
				if (ret < 0)
					break;

				size_t need = (size_t)rn + 1u;
				if (write_off + need > sizeof(dir_pool)) {
					ret = GAMEOS_SS_ERR_SAV_BAD_ENTRY;
					break;
				}
				memcpy(&dir_pool[write_off], child_rel, need);
				write_off += (uint32_t)need;
				entry_count++;
			} else {
				/* Prefer SCE_O_NOBUF so we do not attach a BuffCache to live PFS files.db */
				SceUID sfd = ksceIoOpen(child_src, SCE_O_RDONLY | SCE_O_NOBUF, 0);
				if (sfd < 0)
					sfd = ksceIoOpen(child_src, SCE_O_RDONLY, 0);
				if (sfd < 0) {
					ret = sfd;
					break;
				}

				SceOff fsize = ksceIoLseek(sfd, 0, SCE_SEEK_END);
				SceOff sret  = (fsize >= 0) ? ksceIoLseek(sfd, 0, SCE_SEEK_SET) : fsize;
				if (fsize < 0 || sret < 0) {
					ksceIoClose(sfd);
					ret = (fsize < 0) ? (int)fsize : (int)sret;
					break;
				}

				rec.is_dir    = 0u;
				rec.data_size = (uint64_t)fsize;

				ret = archive_write_all(afd, &rec, sizeof(rec), &crc, &payload_bytes);
				if (ret == 0)
					ret = archive_write_all(afd, child_rel, (size_t)rn, &crc, &payload_bytes);

				uint64_t rem = (uint64_t)fsize;
				while (ret == 0 && rem > 0u) {
					size_t chunk = (rem > sizeof(copy_buf)) ? sizeof(copy_buf) : (size_t)rem;
					int got = ksceIoRead(sfd, copy_buf, (SceSize)chunk);
					if (got <= 0) {
						ret = (got < 0) ? got : GAMEOS_SS_ERR_SAV_TRUNCATED;
						break;
					}
					ret = archive_write_all(afd, copy_buf, (size_t)got, &crc, &payload_bytes);
					rem -= (uint64_t)got;
				}

				ksceIoClose(sfd);
				if (ret < 0)
					break;

				entry_count++;
			}
		}

		ksceIoDclose(dfd);
	}

	/* Guard against producing a sce_sys-only archive when sce_pfs/files.db exists on disk */
	if (ret == 0 && (flags & GAMEOS_SS_SAV_FLAG_HAS_SYS) && !(flags & GAMEOS_SS_SAV_FLAG_HAS_PFS)) {
		snprintf(child_src, sizeof(child_src), "%s/sce_pfs/files.db", savedata_src);
		SceIoStat probe;
		int probe_rc = ksceIoGetstat(child_src, &probe);
		if (probe_rc >= 0)
			ret = GAMEOS_SS_ERR_SAV_MISSING_PFS;
		else if (probe_rc == ERRNO_ENOENT)
			flags |= GAMEOS_SS_SAV_FLAG_NO_PFS;
		else
			ret = probe_rc;
	}

	if (ret == 0) {
		hdr.magic         = GAMEOS_SS_SAV_MAGIC;
		hdr.version       = GAMEOS_SS_SAV_VERSION;
		hdr.flags         = flags | GAMEOS_SS_SAV_FLAG_COMPLETE;
		hdr.entry_count   = entry_count;
		hdr.payload_bytes = payload_bytes;
		hdr.payload_crc32 = crc ^ 0xFFFFFFFFu;
		hdr.root_mode     = (uint32_t)root_st.st_mode;
		hdr.root_attr     = (uint32_t)root_st.st_attr;
		snprintf(hdr.savedata_id, sizeof(hdr.savedata_id), "%s", savedata_tid);

		SceOff seek0 = ksceIoLseek(afd, 0, SCE_SEEK_SET);
		if (seek0 < 0) {
			ret = (int)seek0;
		} else if (ksceIoWrite(afd, &hdr, sizeof(hdr)) != (int)sizeof(hdr)) {
			ret = GAMEOS_SS_ERR_SAV_IO;
		} else {
			SceOff final_sz = ksceIoLseek(afd, 0, SCE_SEEK_END);
			if (final_sz < 0)
				ret = (int)final_sz;
			else if ((uint64_t)final_sz != (uint64_t)sizeof(hdr) + payload_bytes)
				ret = GAMEOS_SS_ERR_SAV_SIZE_MISMATCH;
		}
	}

	ksceIoClose(afd);

	g_last_sav_rc      = ret;
	g_last_sav_entries = entry_count;
	g_last_sav_bytes   = (uint32_t)payload_bytes;
	g_last_sav_flags   = hdr.flags;

	if (ret < 0) {
		ksceIoRemove(sav_tmp_path);
		return ret;
	}

	*out_wrote_archive = 1;
	return 0;
}

static int preallocate_state_file(const char *path, uint32_t target_bytes)
{
	SceUID fd = ksceIoOpen(path, SCE_O_RDWR | SCE_O_CREAT, 0666);
	if (fd < 0)
		return GAMEOS_SS_ERR_PREALLOC;

	SceOff cur_size = ksceIoLseek(fd, 0, SCE_SEEK_END);
	if (cur_size < 0) {
		ksceIoClose(fd);
		return GAMEOS_SS_ERR_PREALLOC;
	}

	if ((uint64_t)cur_size < (uint64_t)target_bytes) {
		if (ksceIoLseek(fd, (SceOff)(target_bytes - 1u), SCE_SEEK_SET) < 0) {
			ksceIoClose(fd);
			return GAMEOS_SS_ERR_PREALLOC;
		}

		uint8_t zero = 0u;
		if (ksceIoWrite(fd, &zero, 1) != 1) {
			ksceIoClose(fd);
			return GAMEOS_SS_ERR_PREALLOC;
		}
	}

	ksceIoClose(fd);
	return GAMEOS_SS_OK;
}

static int write_meta_file(const char *path, const GameosStateMeta *meta)
{
	SceUID fd = ksceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
	if (fd < 0)
		return fd;

	int wr = ksceIoWrite(fd, meta, sizeof(*meta));
	ksceIoClose(fd);
	return (wr == (int)sizeof(*meta)) ? 0 : (wr < 0 ? wr : -1);
}

static void write_savestate_diag_log(int chstat_ret, int meta_ret)
{
	static char buf[512];
	int n = snprintf(
		buf, sizeof(buf),
		"mode=%u slot=%u res=%d step=%u sub=%d\n"
		"reg0=0x%08x reg1=0x%08x hw=0x%08x dolce=%u ttbcr_n=%u ttbs=%u\n"
		"bytes=%u mapped=%u nonzero=%u chunks=%u ms=%u\n"
		"sav_rc=0x%08x sav_promote=0x%08x sav_entries=%u sav_bytes=%u sav_flags=0x%x\n"
		"chstat=0x%08x meta=0x%08x path=%s\n",
		(unsigned)g_ss_pargs.mode,
		(unsigned)g_ss_pargs.slot,
		(int)g_ss_pargs.result,
		(unsigned)g_ss_pargs.diag_step,
		(int)g_ss_pargs.diag_sub,
		(unsigned)g_ss_pargs.diag_reg0,
		(unsigned)g_ss_pargs.diag_reg1,
		(unsigned)g_ss_pargs.hardware_info,
		(unsigned)g_ss_pargs.is_dolce,
		(unsigned)g_ss_pargs.ttbcr_n,
		(unsigned)g_ss_pargs.ttbr_count,
		(unsigned)g_ss_pargs.actual_bytes,
		(unsigned)g_ss_pargs.mapped_pages,
		(unsigned)g_ss_pargs.nonzero_pages,
		(unsigned)g_ss_pargs.chunk_count,
		(unsigned)g_ss_pargs.elapsed_ms,
		(unsigned)g_last_sav_rc,
		(unsigned)g_last_sav_promote_rc,
		(unsigned)g_last_sav_entries,
		(unsigned)g_last_sav_bytes,
		(unsigned)g_last_sav_flags,
		(unsigned)chstat_ret,
		(unsigned)meta_ret,
		g_ss_pargs.rel_path);
	if (n <= 0)
		return;
	if (n >= (int)sizeof(buf))
		n = (int)sizeof(buf) - 1;

	SceUID fd = ksceIoOpen("ur0:gameos/savestate.log",
	                       SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
	if (fd >= 0) {
		ksceIoWrite(fd, buf, (SceSize)n);
		ksceIoClose(fd);
		ksceIoSync("ur0:", 0);
	}
}

/* ============================================================================
 * Public API
 * ============================================================================ */

static int resolve_module_segments(const char *mod_name, SceUID *out_modid, uint8_t **seg0, uint8_t **seg1)
{
	tai_module_info_t tinfo;
	memset(&tinfo, 0, sizeof(tinfo));
	tinfo.size = sizeof(tinfo);

	if (taiGetModuleInfoForKernel(KERNEL_PID, mod_name, &tinfo) < 0)
		return -1;

	SceKernelModuleInfo kinfo;
	memset(&kinfo, 0, sizeof(kinfo));
	kinfo.size = sizeof(kinfo);

	if (gameosGetModuleInfo(KERNEL_PID, tinfo.modid, &kinfo) < 0)
		return -1;

	if (out_modid)
		*out_modid = tinfo.modid;
	if (seg0)
		*seg0 = (uint8_t *)kinfo.segments[0].vaddr;
	if (seg1)
		*seg1 = (uint8_t *)kinfo.segments[1].vaddr;

	return 0;
}

int gameos_savestate_init(
	int                    ux0_is_sd2vita,
	uint32_t               active_profile,
	SceUID                 budget_kernel,
	SceUID                 budget_shell,
	SceUID                 budget_game,
	GameosSaveStateToastCb toast_cb)
{
	memset(&g_ss_pargs, 0, sizeof(g_ss_pargs));
	g_ss_payload_size = savestate_bin_len;

	g_ux0_is_sd2vita = ux0_is_sd2vita;
	g_active_profile = active_profile;
	g_is_dolce       = (uint32_t)(gameosSblAimgrIsGenuineDolce() ? 1u : 0u);
	g_hardware_info  = gameosSysconGetHardwareInfo();
	g_budget_kernel  = budget_kernel;
	g_budget_shell   = budget_shell;
	g_budget_game    = budget_game;
	g_toast_cb       = toast_cb;

	/* Resolve SceRtc g_rtc_ctx (seg1 + 0, identical on 3.60 & 3.65) */
	uint8_t *rtc_seg1 = NULL;
	if (resolve_module_segments("SceRtc", NULL, NULL, &rtc_seg1) == 0)
		g_rtc_ctx = rtc_seg1;

	/* Resolve SceIofilemgr offsets */
	uint8_t *io_seg0 = NULL;
	uint8_t *io_seg1 = NULL;
	if (resolve_module_segments("SceIofilemgr", NULL, &io_seg0, &io_seg1) == 0) {
		fn_clear_ncache          = (int (*)(void *, int))(io_seg0 + IOFILEMGR_CLEAR_NCACHE_OFF);
		fn_invalidate_buff_cache = (int (*)(void *, void *))(io_seg0 + IOFILEMGR_INVAL_BUFF_OFF);
		g_num_vnodes             = (uint32_t  *)(io_seg1 + IOFILEMGR_SEG1_NUM_VNODES);
		g_vnodes                 = (uintptr_t *)(io_seg1 + IOFILEMGR_SEG1_VNODES);
		g_vnode_size             = (uint32_t  *)(io_seg1 + IOFILEMGR_SEG1_VNODE_SIZE);
	}

	/* Resolve SceExfatfs offsets and allow UVFAT_ReadManagementArea on remount */
	SceUID exfat_modid = INVALID_UID;
	uint8_t *ef_seg0   = NULL;
	uint8_t *ef_seg1   = NULL;
	if (resolve_module_segments("SceExfatfs", &exfat_modid, &ef_seg0, &ef_seg1) == 0) {
		fn_uvfat_mount           = (int  (*)(void *, const char *, int, uint32_t *))(ef_seg0 + EXFATFS_UVFAT_MOUNT_OFF);
		fn_uvfat_search          = (int  (*)(void *, void *, void *, void *, void *))(ef_seg0 + EXFATFS_UVFAT_SEARCH_OFF);
		fn_uvfat_get_parent      = (void *(*)(void *, void *, const char *))(ef_seg0 + EXFATFS_UVFAT_GET_PARENT_OFF);
		fn_uvfat_release_fnode   = (int  (*)(void *, void *))(ef_seg0 + EXFATFS_UVFAT_RELEASE_OFF);
		fn_cleanup_cluster_cache = (int  (*)(void *))(ef_seg0 + EXFATFS_CLEANUP_CACHE_OFF);
		fn_inval_cluster_cache   = (int  (*)(void *))(ef_seg0 + EXFATFS_INVAL_CACHE_OFF);
		fn_free_fp_cache         = (int  (*)(void *))(ef_seg0 + EXFATFS_FREE_FP_CACHE_OFF);
		fn_sfree                 = (int  (*)(void *, int))(ef_seg0 + EXFATFS_SFREE_OFF);
		fn_utf16_to_utf8         = (int  (*)(char *, int, short *))(ef_seg0 + EXFATFS_UTF16_TO_UTF8_OFF);
		g_exfat_shared_res       = ef_seg1 + EXFATFS_SEG1_SHARED_RES_OFF;

		uint32_t nop_nop = EXFATFS_THUMB_NOP_NOP;
		g_exfat_inject = taiInjectDataForKernel(
			KERNEL_PID, exfat_modid, 0, EXFATFS_READ_MGMT_PATCH_OFF, &nop_nop, sizeof(nop_nop));
	}

	/* Hook SceSysconForDriver_E26488B9 to intercept soft-reset resume context during SAVE */
	g_syscon_hook = taiHookFunctionExportForKernel(
		KERNEL_PID,
		&g_syscon_hook_ref,
		"SceSyscon",
		NID_LIB_SYSCON_DRIVER,
		NID_SYSCON_WRITE_SCRATCHPAD,
		hook_syscon_write_scratchpad);

	g_initialized = (g_syscon_hook >= 0);
	return g_initialized ? GAMEOS_SS_OK : -1;
}

void gameos_savestate_shutdown(void)
{
	if (g_syscon_hook >= 0) {
		taiHookReleaseForKernel(g_syscon_hook, g_syscon_hook_ref);
		g_syscon_hook     = INVALID_UID;
		g_syscon_hook_ref = 0;
	}

	if (g_exfat_inject >= 0) {
		taiInjectReleaseForKernel(g_exfat_inject);
		g_exfat_inject = INVALID_UID;
	}

	g_initialized = 0;
}

void gameos_savestate_set_active_game(SceUID pid, const char *target_path)
{
	g_active_pid = pid;
	memset(g_active_title_id,     0, sizeof(g_active_title_id));
	memset(g_active_savedata_tid, 0, sizeof(g_active_savedata_tid));
	memset(g_active_title_name,   0, sizeof(g_active_title_name));

	if (target_path && target_path[0] != '\0') {
		/* Locate parent directory of target executable to read sce_sys/param.sfo */
		const char *slash = NULL;
		for (const char *p = target_path; *p != '\0'; p++) {
			if (*p == '/')
				slash = p;
		}
		if (slash && slash > target_path) {
			size_t dir_len = (size_t)(slash - target_path);
			char sfo_path[288];
			if (dir_len + 20u < sizeof(sfo_path)) {
				memcpy(sfo_path, target_path, dir_len);
				snprintf(sfo_path + dir_len, sizeof(sfo_path) - dir_len,
				         "/sce_sys/param.sfo");
				read_sfo_metadata(
					sfo_path,
					g_active_title_id,     sizeof(g_active_title_id),
					g_active_savedata_tid, sizeof(g_active_savedata_tid),
					g_active_title_name,   sizeof(g_active_title_name));
			}
		}

		if (g_active_title_id[0] == '\0')
			extract_title_id_from_path(target_path, g_active_title_id,
			                           sizeof(g_active_title_id));
	}

	if (g_active_title_id[0] == '\0' && pid >= 0) {
		char tid[32];
		memset(tid, 0, sizeof(tid));
		if (gameosSysrootGetProcessTitleId(pid, tid, sizeof(tid)) >= 0 && tid[0] != '\0')
			snprintf(g_active_title_id, sizeof(g_active_title_id), "%s", tid);
	}

	if (g_active_savedata_tid[0] == '\0' && g_active_title_id[0] != '\0')
		snprintf(g_active_savedata_tid, sizeof(g_active_savedata_tid),
		         "%s", g_active_title_id);

	if (g_active_title_name[0] == '\0' && g_active_title_id[0] != '\0')
		snprintf(g_active_title_name, sizeof(g_active_title_name),
		         "%s", g_active_title_id);
}

int gameos_savestate_is_busy(void)
{
	return g_save_busy;
}

int gameos_savestate_save(int slot, char *status_out, size_t status_sz)
{
	if (!g_initialized) {
		snprintf(status_out, status_sz, "Save State unavailable");
		return -1;
	}
	if (g_save_busy) {
		snprintf(status_out, status_sz, "Save already in progress");
		return GAMEOS_SS_ERR_BUSY;
	}
	if (slot < 1 || slot > (int)GAMEOS_SS_MAX_SLOTS) {
		snprintf(status_out, status_sz, "Invalid slot");
		return -1;
	}
	if (!g_ux0_is_sd2vita) {
		snprintf(status_out, status_sz, "SD2Vita ux0 required");
		return GAMEOS_SS_ERR_NO_SD2VITA;
	}

	char title_id[GAMEOS_SS_TITLEID_MAX];
	char savedata_tid[GAMEOS_SS_TITLEID_MAX];
	memset(title_id,     0, sizeof(title_id));
	memset(savedata_tid, 0, sizeof(savedata_tid));

	if (g_active_title_id[0] != '\0') {
		snprintf(title_id, sizeof(title_id), "%s", g_active_title_id);
		snprintf(savedata_tid, sizeof(savedata_tid), "%s",
		         g_active_savedata_tid[0] ? g_active_savedata_tid : g_active_title_id);
	} else if (find_foreground_title_id(title_id, sizeof(title_id)) == GAMEOS_SS_OK) {
		snprintf(savedata_tid, sizeof(savedata_tid), "%s", title_id);
	} else {
		snprintf(status_out, status_sz, "No active game found");
		return GAMEOS_SS_ERR_NO_GAME;
	}

	uint32_t prealloc_bytes = estimate_worst_case_state_bytes();

	/* Verify free space on ux0: before creating files */
	SceIoDevInfo dev_info;
	memset(&dev_info, 0, sizeof(dev_info));
	if (ksceIoDevctl("ux0:", 0x3001, NULL, 0, &dev_info, sizeof(dev_info)) >= 0) {
		uint64_t required = (uint64_t)prealloc_bytes + FREE_SPACE_GUARD_BYTES;
		if (dev_info.free_size < 0 || (uint64_t)dev_info.free_size < required) {
			snprintf(status_out, status_sz, "Need %u MiB free on ux0",
			         (unsigned)((required + 0xFFFFFu) >> 20));
			return GAMEOS_SS_ERR_NO_SPACE;
		}
	}

	if (g_toast_cb) {
		char prep[48];
		snprintf(prep, sizeof(prep), "Preparing Slot %d...", slot);
		g_toast_cb(prep);
	}

	/* Ensure directory hierarchy exists */
	ksceIoMkdir("ux0:gameos", 0777);
	ksceIoMkdir(GAMEOS_SS_ROOT_DIR, 0777);

	char title_dir[128];
	snprintf(title_dir, sizeof(title_dir), "%s/%s", GAMEOS_SS_ROOT_DIR, title_id);
	ksceIoMkdir(title_dir, 0777);

	/* Archive game savedata atomically into slot<N>.sav.tmp before pre-allocating */
	char savedata_src[128];
	snprintf(savedata_src, sizeof(savedata_src), "%s/%s", GAMEOS_SS_SAVEDATA_DIR, savedata_tid);
	snprintf(g_pending_sav_path,        sizeof(g_pending_sav_path),        "%s/slot%d.sav",     title_dir, slot);
	snprintf(g_pending_sav_tmp_path,    sizeof(g_pending_sav_tmp_path),    "%s/slot%d.sav.tmp", title_dir, slot);
	snprintf(g_pending_legacy_save_dir, sizeof(g_pending_legacy_save_dir), "%s/slot%d_save",    title_dir, slot);

	ksceIoRemove(g_pending_sav_tmp_path);
	g_pending_sav_has_tmp = 0;

	int prev_perm   = ksceKernelSetPermission(KERNEL_ACCESS_LEVEL);
	SceUID prev_pid = ksceKernelSetProcessIdToTLS(KERNEL_PID);
	int sav_ret     = archive_savedata_kernel(
		savedata_src, g_pending_sav_tmp_path, savedata_tid, &g_pending_sav_has_tmp);
	ksceKernelSetProcessIdToTLS(prev_pid);
	ksceKernelSetPermission(prev_perm);

	if (sav_ret < 0) {
		write_savestate_diag_log(0, 0);
		snprintf(status_out, status_sz, "Savedata backup failed (0x%08X)", (unsigned)sav_ret);
		return GAMEOS_SS_ERR_SAVEDATA;
	}

	/* Pre-allocate slot<N>.gsv so bare-metal I/O writes strictly to owned sectors */
	snprintf(g_pending_gsv_path,  sizeof(g_pending_gsv_path),  "%s/slot%d.gsv",  title_dir, slot);
	snprintf(g_pending_meta_path, sizeof(g_pending_meta_path), "%s/slot%d.meta", title_dir, slot);

	int ret = preallocate_state_file(g_pending_gsv_path, prealloc_bytes);
	if (ret < 0) {
		ksceIoRemove(g_pending_sav_tmp_path);
		g_pending_sav_has_tmp = 0;
		snprintf(status_out, status_sz, "Pre-allocation failed");
		return ret;
	}

	/* Populate preliminary metadata (valid = 0 until post-SAVE commit) */
	memset(&g_pending_meta, 0, sizeof(g_pending_meta));
	g_pending_meta.magic      = GAMEOS_SS_META_MAGIC;
	g_pending_meta.version    = GAMEOS_SS_FORMAT_VERSION;
	g_pending_meta.valid      = 0u;
	g_pending_meta.slot       = (uint32_t)slot;
	g_pending_meta.fw_version = GAMEOS_BUILD_FW_ID;
	g_pending_meta.profile    = g_active_profile;
	snprintf(g_pending_meta.title_id, sizeof(g_pending_meta.title_id), "%s", title_id);
	snprintf(g_pending_meta.savedata_id, sizeof(g_pending_meta.savedata_id), "%s", savedata_tid);
	if (g_active_title_name[0] != '\0')
		snprintf(g_pending_meta.title_name, sizeof(g_pending_meta.title_name),
		         "%s", g_active_title_name);
	else
		read_title_name_from_sfo(title_id, g_pending_meta.title_name,
		                         sizeof(g_pending_meta.title_name));

	GameosDateTime now;
	memset(&now, 0, sizeof(now));
	if (gameosRtcGetCurrentClockLocalTime(&now) == 0) {
		g_pending_meta.year   = now.year;
		g_pending_meta.month  = (uint8_t)now.month;
		g_pending_meta.day    = (uint8_t)now.day;
		g_pending_meta.hour   = (uint8_t)now.hour;
		g_pending_meta.minute = (uint8_t)now.minute;
		g_pending_meta.second = (uint8_t)now.second;
	}

	write_meta_file(g_pending_meta_path, &g_pending_meta);
	ksceIoSync("ux0:", 0);

	/* Arm bare-metal SAVE handoff and reset 4-core trampoline barriers */
	memset(&g_ss_pargs, 0, sizeof(g_ss_pargs));
	g_ss_pargs.mode          = GAMEOS_SS_MODE_SAVE;
	g_ss_pargs.fw_version    = GAMEOS_BUILD_FW_ID;
	g_ss_pargs.profile       = g_active_profile;
	g_ss_pargs.slot          = (uint32_t)slot;
	g_ss_pargs.is_dolce      = g_is_dolce;
	g_ss_pargs.hardware_info = g_hardware_info;
	snprintf(g_ss_pargs.rel_path, sizeof(g_ss_pargs.rel_path),
	         "gameos/savestates/%s/slot%d.gsv", title_id, slot);
	snprintf(g_ss_pargs.title_id, sizeof(g_ss_pargs.title_id), "%s", title_id);

	for (int i = 0; i < 4; i++)
		g_ss_tramp_arrived[i] = 0u;
	g_ss_tramp_go[0] = 0u;
	g_save_busy      = 1;
	__sync_synchronize();

	snprintf(status_out, status_sz, "Saving Slot %d...", slot);
	gameosPowerRequestSoftReset();
	return GAMEOS_SS_OK;
}

static void wait_sd2vita_online_after_resume(void)
{
	/* Wait until SceSdstor's sdintr_resume_usd finishes re-initializing SD2Vita */
	for (int i = 0; i < 150; i++) {
		SceUID fd = ksceIoOpen("sdstor0:gcd-lp-act-entire", SCE_O_RDONLY, 0);
		if (fd >= 0) {
			ksceIoClose(fd);
			return;
		}
		ksceKernelDelayThread(10000);
	}
}

void gameos_savestate_on_sysevent(int resume, int eventid)
{
	if (g_ss_pargs.mode == GAMEOS_SS_MODE_NONE)
		return;

	if (!resume) {
		if ((uint32_t)eventid == GAMEOS_SYSEVENT_SUSPEND_COMMIT &&
		    g_ss_pargs.mode == GAMEOS_SS_MODE_SAVE) {
			if (g_rtc_ctx)
				memcpy(g_ss_pargs.rtc_ctx, g_rtc_ctx, GAMEOS_SS_RTC_CTX_SIZE);

			map_compat_sram_1to1();
			capture_all_ttbrs();
		}
		return;
	}

	if ((uint32_t)eventid == GAMEOS_SYSEVENT_RESUME_START) {
		/* Pull bare-metal results (and stock OS rtc_ctx on LOAD) from Compat SRAM */
		memcpy(&g_ss_pargs, (const void *)GAMEOS_SS_ARGS_PA, sizeof(g_ss_pargs));

		if (g_ss_pargs.mode == GAMEOS_SS_MODE_LOAD && g_rtc_ctx)
			memcpy(g_rtc_ctx, g_ss_pargs.rtc_ctx, GAMEOS_SS_RTC_CTX_SIZE);
		return;
	}

	if ((uint32_t)eventid == GAMEOS_SYSEVENT_RESUME_COMPLETE) {
		wait_sd2vita_online_after_resume();

		char toast[64];
		toast[0] = '\0';

		int chstat_ret = 0;
		int meta_ret   = 0;

		if (g_ss_pargs.mode == GAMEOS_SS_MODE_SAVE) {
			if (g_ss_pargs.result == GAMEOS_SS_OK) {
				/* Truncate pre-allocated .gsv to exact compressed byte size */
				SceIoStat st;
				memset(&st, 0, sizeof(st));
				st.st_size = (SceOff)g_ss_pargs.actual_bytes;
				chstat_ret = ksceIoChstat(g_pending_gsv_path, &st, SCE_CST_SIZE);

				/* Atomically promote slot<N>.sav.tmp -> slot<N>.sav and drop legacy dir */
				int prev_perm   = ksceKernelSetPermission(KERNEL_ACCESS_LEVEL);
				SceUID prev_pid = ksceKernelSetProcessIdToTLS(KERNEL_PID);
				if (g_pending_sav_has_tmp) {
					ksceIoRemove(g_pending_sav_path);
					g_last_sav_promote_rc = ksceIoRename(g_pending_sav_tmp_path, g_pending_sav_path);
					if (g_last_sav_promote_rc < 0)
						ksceIoRemove(g_pending_sav_tmp_path);
				} else {
					ksceIoRemove(g_pending_sav_path);
					ksceIoRemove(g_pending_sav_tmp_path);
				}
				g_pending_sav_has_tmp = 0;
				remove_dir_iterative(g_pending_legacy_save_dir);
				ksceKernelSetProcessIdToTLS(prev_pid);
				ksceKernelSetPermission(prev_perm);

				g_pending_meta.valid         = 1u;
				g_pending_meta.state_bytes   = g_ss_pargs.actual_bytes;
				g_pending_meta.mapped_bytes  = g_ss_pargs.mapped_pages * GAMEOS_SS_PAGE_SIZE;
				g_pending_meta.nonzero_bytes = g_ss_pargs.nonzero_pages * GAMEOS_SS_PAGE_SIZE;
				meta_ret = write_meta_file(g_pending_meta_path, &g_pending_meta);
				ksceIoSync("ux0:", 0);

				uint32_t mb10 = (uint32_t)(((uint64_t)g_ss_pargs.actual_bytes * 10u) >> 20);
				uint32_t s10  = (g_ss_pargs.elapsed_ms + 50u) / 100u;
				snprintf(toast, sizeof(toast), "Saved Slot %u (%u.%uMB %u.%us)",
				         (unsigned)g_ss_pargs.slot,
				         (unsigned)(mb10 / 10u), (unsigned)(mb10 % 10u),
				         (unsigned)(s10  / 10u), (unsigned)(s10  % 10u));
			} else {
				ksceIoRemove(g_pending_gsv_path);
				ksceIoRemove(g_pending_meta_path);
				ksceIoRemove(g_pending_sav_tmp_path);
				g_pending_sav_has_tmp = 0;
				ksceIoSync("ux0:", 0);
				snprintf(toast, sizeof(toast), "Save Failed (%d s%u/%d)",
				         (int)g_ss_pargs.result,
				         (unsigned)g_ss_pargs.diag_step,
				         (int)g_ss_pargs.diag_sub);
			}
		} else if (g_ss_pargs.mode == GAMEOS_SS_MODE_LOAD) {
			/* Refresh SceIofilemgr + SceExfatfs caches before user threads unfreeze */
			refresh_filesystem_after_load();

			uint32_t s10 = (g_ss_pargs.elapsed_ms + 50u) / 100u;
			snprintf(toast, sizeof(toast), "State Loaded (%u.%us)",
			         (unsigned)(s10 / 10u), (unsigned)(s10 % 10u));
		}

		write_savestate_diag_log(chstat_ret, meta_ret);

		g_ss_pargs.mode = GAMEOS_SS_MODE_NONE;
		g_save_busy     = 0;
		__sync_synchronize();

		if (g_toast_cb && toast[0] != '\0')
			g_toast_cb(toast);
	}
}
