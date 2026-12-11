// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * GameOS Stock OS warm-reset loader kernel module
 *
 * Copyright (C) 2026 shoui520
 */

#include <stdint.h>
#include <string.h>
#include <psp2kern/io/dirent.h>
#include <psp2kern/io/fcntl.h>
#include <psp2kern/io/stat.h>
#include <psp2kern/kernel/aimgr.h>
#include <psp2kern/kernel/cpu.h>
#include <psp2kern/kernel/modulemgr.h>
#include <psp2kern/kernel/sysclib.h>
#include <psp2kern/kernel/sysmem.h>
#include <psp2kern/kernel/sysroot.h>
#include <psp2kern/kernel/threadmgr.h>
#include <psp2kern/power.h>
#include <taihen.h>

#include "../../include/gameos_shared.h"
#include "../../include/gameos_savestate.h"
#include "../../build/trampoline_bin.h"
#include "../../build/load_state_trampoline_bin.h"
#include "../../build/savestate_bin.h"

extern int ksceKernelGetModuleInfoByAddr(uintptr_t addr, SceKernelModuleInfo *info);

#define GAMEOS_LOADER_VERSION			0x00010401u

/* kernel thread access level & FATFS class modes */
#define KERNEL_ACCESS_LEVEL				0x80
#define KERNEL_FAT_MODE_RW_SYS			0x0006
#define BOOT_CFG_OPEN_MODE				0x186
#define BOOT_CFG_PATH_MAX				256u
#define FW_TARGET_BUF_MAX				16u
#define ASCII_PRINTABLE_MIN				0x20u

#define SAV_COPY_CHUNK_BYTES			(16u * 1024u)
#define SAV_RM_POOL_BYTES				(16u * 1024u)
#define SAV_RM_MAX_DIRS					256u
#define ERRNO_ENOENT					((int)0x80010002u)
#define ERRNO_EEXIST					((int)0x80010011u)
#define RESTORE_DIAG_LOG_PATH			"ur0:gameos/restore.log"

/* SceSysmem module fingerprints for unspoofable CEX identification */
#define SYSMEM_NID_360_CEX				0x3380B323u
#define SYSMEM_NID_365_CEX				0x4DC73B57u
#define SYSMEM_NID_368_CEX				0x508C7182u
#define SYSMEM_NID_374_CEX				0xDCF937EFu
#define GAMEOS_FW_368					0x03680000u
#define GAMEOS_FW_374					0x03740000u

/* SceKblParam real firmware offset (written by second_loader, never spoofed) */
#define KBL_OFF_CURRENT_FW_VERSION		0x04u
#define FW_MAJOR_MINOR_MASK				0xFFFF0000u

/* SceSysconForDriver hook NIDs and scratchpad offset */
#define NID_LIB_SYSCON_DRIVER			0x60A35F64u
#define NID_SYSCON_WRITE_SCRATCHPAD		0xE26488B9u
#define SYSCON_SCRATCHPAD_SUSPEND_OFF	0x0Cu

/* staging buffer geometry and physical bounds */
#define STAGE_ALLOC_SIZE				0x00200000u
#define ALIGN_1M_MASK					0x000FFFFFu
#define L1_TABLE_SIZE					0x00004000u
#define TRAMPOLINE_MAX_SIZE				0x00004000u
#define SKBL_SUSPEND_MIN_PA				0x40200000u
#define SKBL_SUSPEND_MAX_PA				0x50000000u

/* L1 section indices and physical addresses */
#define PA_COMPAT_0						0x1C000000u
#define PA_COMPAT_1						0x1C100000u
#define PA_COMPAT_SRAM					0x1F000000u
#define PA_KBL_PARAM_SECTION			0x40200000u
#define L1_IDX_COMPAT_0					0x1C0u
#define L1_IDX_COMPAT_1					0x1C1u
#define L1_IDX_COMPAT_SRAM				0x1F0u
#define L1_IDX_COMPAT_ALIAS				0x800u
#define L1_IDX_DEVICE_E20				0xE20u
#define L1_IDX_KBL_PARAM				0x402u
#define NSKBL_WINDOW_SECTIONS			16u

/* offsets inside GameosStageBuf for save-state LOAD staging */
#define STAGE_OFF_LOAD_ARGS				0x00009000u
#define STAGE_OFF_LOAD_PAYLOAD			0x00010000u
#define STAGE_MAX_LOAD_PAYLOAD			0x000E0000u

/* L1 section descriptors and CP15 resume values */
#define DESC_NORMAL_NC_EXEC				0x00091402u
#define DESC_DEVICE_E20					0xE2090402u
#define RESUME_SCTLR					0x20C5587Du
#define RESUME_TTBR_ATTR				0x00000042u
#define CP15_CPACR_FULL_FP				0x00F00000u
#define CP15_DACR_ALL_CLIENT			0x55555555u
#define CP15_CONTEXTIDR_BOOT			0x000000F7u

/* SceKblParam layout */
#define KBL_PARAM_SIZE					0x200u
#define KBL_OFF_BOOT_TYPE_IND1			0x6Cu
#define KBL_OFF_POWEROFF_FACTOR			0xC0u
#define KBL_OFF_WAKEUP_FACTOR			0xC4u
#define KBL_OFF_SUSPENDINFO_ADR			0xD0u
#define KBL_OFF_HARDWARE_INFO			0xD4u
#define KBL_OFF_MAGIC					0xFCu
#define KBL_BOOT_TYPE_RESUME			0x00020000u
#define KBL_WAKEUP_NORMAL_POWERON		4u
#define KBL_MAGIC						0xCBAC03AAu

#define INVALID_UID						(-1)

typedef struct LoaderProfileFiles {
	const char *nsbl_path;
	const char *bundle_path;
	const char *config_path;
	int         has_network;
} LoaderProfileFiles;

static const LoaderProfileFiles s_profile_files[GAMEOS_PROFILE_COUNT] = {
	[GAMEOS_PROFILE_DEFAULT] = {
		.nsbl_path   = GAMEOS_NSBL_DEFAULT_PATH,
		.bundle_path = GAMEOS_BUNDLE_DEFAULT_PATH,
		.config_path = "ur0:gameos/psp2config.txt",
		.has_network = 0,
	},
	[GAMEOS_PROFILE_VENEZIA] = {
		.nsbl_path   = GAMEOS_NSBL_DEFAULT_PATH,
		.bundle_path = GAMEOS_BUNDLE_VENEZIA_PATH,
		.config_path = "ur0:gameos/psp2config.txt",
		.has_network = 0,
	},
	[GAMEOS_PROFILE_NETWORK] = {
		.nsbl_path   = GAMEOS_NSBL_NET_PATH,
		.bundle_path = GAMEOS_BUNDLE_NET_PATH,
		.config_path = "ur0:gameos/psp2cfg_n.txt",
		.has_network = 1,
	},
	[GAMEOS_PROFILE_VENEZIA_NETWORK] = {
		.nsbl_path   = GAMEOS_NSBL_NET_PATH,
		.bundle_path = GAMEOS_BUNDLE_VENEZIA_NET_PATH,
		.config_path = "ur0:gameos/psp2cfg_n.txt",
		.has_network = 1,
	},
};

static SceUID            g_hook_uid   = INVALID_UID;
static tai_hook_ref_t    g_hook_ref;

static SceUID            g_stage_uid  = INVALID_UID;
static volatile uint32_t g_armed      = 0;
static volatile uint32_t g_monitor_pa = 0;

static int hook_syscon_write_scratchpad(uint32_t offset, const void *data, uint32_t size)
{
	if (!g_armed || offset != SYSCON_SCRATCHPAD_SUSPEND_OFF || size != sizeof(uint32_t) || !data)
		return TAI_CONTINUE(int, g_hook_ref, offset, data, size);

	if (*(const uint32_t *)data == 0u)
		return TAI_CONTINUE(int, g_hook_ref, offset, data, size);

	uint32_t patched_pa = g_monitor_pa;
	return TAI_CONTINUE(int, g_hook_ref, offset, &patched_pa, size);
}

static int kernel_file_exists(const char *path)
{
	SceIoStat st;
	if (ksceIoGetstat(path, &st) < 0)
		return 0;

	return (st.st_size > 0) ? 1 : 0;
}

static uint32_t detect_real_fw_kernel(void)
{
	tai_module_info_t mod;
	memset(&mod, 0, sizeof(mod));
	mod.size = sizeof(mod);

	if (taiGetModuleInfoForKernel(KERNEL_PID, "SceSysmem", &mod) >= 0) {
		if (mod.module_nid == SYSMEM_NID_360_CEX)
			return GAMEOS_FW_360;
		if (mod.module_nid == SYSMEM_NID_365_CEX)
			return GAMEOS_FW_365;
		if (mod.module_nid == SYSMEM_NID_368_CEX)
			return GAMEOS_FW_368;
		if (mod.module_nid == SYSMEM_NID_374_CEX)
			return GAMEOS_FW_374;
	}

	const uint8_t *kbl = (const uint8_t *)ksceKernelSysrootGetKblParam();
	if (!kbl)
		return GAMEOS_FW_UNKNOWN;

	return *(const uint32_t *)(kbl + KBL_OFF_CURRENT_FW_VERSION);
}

static int installed_fw_matches_host(void)
{
	uint32_t host_fw = detect_real_fw_kernel();
	uint32_t host_mm = host_fw & FW_MAJOR_MINOR_MASK;

	if (host_mm != (GAMEOS_FW_360 & FW_MAJOR_MINOR_MASK) &&
	    host_mm != (GAMEOS_FW_365 & FW_MAJOR_MINOR_MASK))
		return GAMEOS_ERR_UNSUPPORTED_FW;

	SceUID fd = ksceIoOpen(GAMEOS_FW_TARGET_PATH, SCE_O_RDONLY, 0);
	if (fd < 0) {
		/* legacy v1.0.x installs had no .fw_target and were 3.65-only */
		return (host_mm == (GAMEOS_FW_365 & FW_MAJOR_MINOR_MASK))
			? GAMEOS_OK
			: GAMEOS_ERR_FW_MISMATCH;
	}

	char buf[FW_TARGET_BUF_MAX];
	memset(buf, 0, sizeof(buf));
	int rd = ksceIoRead(fd, buf, sizeof(buf) - 1u);
	ksceIoClose(fd);

	if (rd < 4)
		return GAMEOS_ERR_FW_MISMATCH;

	if (memcmp(buf, "3.60", 4) == 0)
		return (host_mm == (GAMEOS_FW_360 & FW_MAJOR_MINOR_MASK))
			? GAMEOS_OK
			: GAMEOS_ERR_FW_MISMATCH;

	if (memcmp(buf, "3.65", 4) == 0)
		return (host_mm == (GAMEOS_FW_365 & FW_MAJOR_MINOR_MASK))
			? GAMEOS_OK
			: GAMEOS_ERR_FW_MISMATCH;

	return GAMEOS_ERR_FW_MISMATCH;
}

static int read_entire_file(const char *path, void *dst, uint32_t max_size, uint32_t *out_size)
{
	SceUID fd = ksceIoOpen(path, SCE_O_RDONLY, 0);
	if (fd < 0)
		return fd;

	int ret = GAMEOS_OK;
	SceOff fsize = ksceIoLseek(fd, 0, SCE_SEEK_END);
	if (fsize <= 0 || (uint64_t)fsize > max_size) {
		ret = (fsize < 0) ? (int)fsize : GAMEOS_ERR_BAD_FILE_SIZE;
		goto out;
	}

	ksceIoLseek(fd, 0, SCE_SEEK_SET);

	uint32_t left = (uint32_t)fsize;
	uint8_t *p    = (uint8_t *)dst;

	while (left > 0) {
		int rd = ksceIoRead(fd, p, left);
		if (rd <= 0) {
			ret = (rd < 0) ? rd : GAMEOS_ERR_SHORT_READ;
			goto out;
		}
		p    += rd;
		left -= (uint32_t)rd;
	}

	*out_size = (uint32_t)fsize;

out:
	ksceIoClose(fd);
	return ret;
}

static void build_l1_table(uint32_t *l1, uint32_t stage_pa)
{
	memset(l1, 0, L1_TABLE_SIZE);

	l1[L1_IDX_COMPAT_SRAM]  = PA_COMPAT_SRAM | DESC_NORMAL_NC_EXEC;
	l1[L1_IDX_COMPAT_ALIAS] = PA_COMPAT_SRAM | DESC_NORMAL_NC_EXEC;
	l1[L1_IDX_DEVICE_E20]   = DESC_DEVICE_E20;

	l1[stage_pa >> 20]      = stage_pa             | DESC_NORMAL_NC_EXEC;
	l1[L1_IDX_KBL_PARAM]    = PA_KBL_PARAM_SECTION | DESC_NORMAL_NC_EXEC;

	for (uint32_t i = 0; i < NSKBL_WINDOW_SECTIONS; i++) {
		uint32_t pa = GAMEOS_PA_NSBL + (i << 20);
		l1[pa >> 20] = pa | DESC_NORMAL_NC_EXEC;
	}
}

static int stage_kbl_param(uint8_t *dst)
{
	const void *live_kbl = ksceKernelSysrootGetKblParam();
	if (!live_kbl)
		return GAMEOS_ERR_NO_KBL_PARAM;

	memcpy(dst, live_kbl, KBL_PARAM_SIZE);

	*(uint32_t *)(dst + KBL_OFF_BOOT_TYPE_IND1) &= ~KBL_BOOT_TYPE_RESUME;
	*(uint32_t *)(dst + KBL_OFF_POWEROFF_FACTOR) = 0u;
	*(uint32_t *)(dst + KBL_OFF_WAKEUP_FACTOR)   = KBL_WAKEUP_NORMAL_POWERON;
	*(uint32_t *)(dst + KBL_OFF_SUSPENDINFO_ADR) = 0u;
	*(uint32_t *)(dst + KBL_OFF_MAGIC)           = KBL_MAGIC;

	return GAMEOS_OK;
}

static void fill_trampoline_header(
	GameosTrampolineHeader *hdr,
	uint32_t nsbl_size,
	uint32_t bundle_size)
{
	hdr->nsbl_size   = nsbl_size;
	hdr->bundle_size = bundle_size;
	hdr->bundle_dst  = GAMEOS_PA_HOOKS;
	hdr->go_flag     = 0;

	for (int i = 0; i < 4; i++)
		hdr->arrived[i] = 0;
}

static void fill_monitor_state(GameosPowerMonitorState *mon, uintptr_t stage_pa)
{
	uint32_t ttbr = (uint32_t)(stage_pa + GAMEOS_OFF_L1_TABLE) | RESUME_TTBR_ATTR;

	mon->size              = sizeof(*mon);
	mon->powerModeArgument = 0u;
	mon->resumeInformation = (uint32_t)(stage_pa + GAMEOS_OFF_RESUME_INFO);
	mon->resumeEntry       = (uint32_t)(stage_pa + GAMEOS_OFF_TRAMPOLINE);

	mon->cp15[0]  = RESUME_SCTLR;
	mon->cp15[1]  = 0u;
	mon->cp15[2]  = CP15_CPACR_FULL_FP;
	mon->cp15[3]  = ttbr;
	mon->cp15[4]  = ttbr;
	mon->cp15[5]  = 0u;
	mon->cp15[6]  = CP15_DACR_ALL_CLIENT;
	mon->cp15[7]  = 0u;
	mon->cp15[8]  = 0u;
	mon->cp15[9]  = 0u;
	mon->cp15[10] = CP15_CONTEXTIDR_BOOT;
	mon->cp15[11] = 0u;
	mon->cp15[12] = 0u;
	mon->cp15[13] = 0u;
}

static void release_stage_buf(void)
{
	g_armed = 0;

	if (g_stage_uid >= 0) {
		ksceKernelFreeMemBlock(g_stage_uid);
		g_stage_uid = INVALID_UID;
	}
}

static int stage_boot_payload(const GameosBootRequest *req, uintptr_t *out_monitor_pa)
{
	if (trampoline_bin_len > TRAMPOLINE_MAX_SIZE)
		return GAMEOS_ERR_TRAMPOLINE_SIZE;

	int fw_ok = installed_fw_matches_host();
	if (fw_ok < 0)
		return fw_ok;

	release_stage_buf();

	/* allocate 2 MiB PhyCont and align up to 1 MiB so the staging window fits one L1 section */
	g_stage_uid = ksceKernelAllocMemBlock(
		"GameosStageBuf",
		SCE_KERNEL_MEMBLOCK_TYPE_KERNEL_ROOT_PHYCONT_NC_RW,
		STAGE_ALLOC_SIZE,
		NULL);
	if (g_stage_uid < 0)
		return g_stage_uid;

	void *raw_va     = NULL;
	uintptr_t raw_pa = 0;
	int ret;

	ret = ksceKernelGetMemBlockBase(g_stage_uid, &raw_va);
	if (ret < 0)
		goto fail;

	ret = ksceKernelVAtoPA(raw_va, &raw_pa);
	if (ret < 0)
		goto fail;

	uintptr_t stage_pa = (raw_pa + ALIGN_1M_MASK) & ~ALIGN_1M_MASK;
	uint8_t *stage_va  = (uint8_t *)raw_va + (stage_pa - raw_pa);

	if (stage_pa < SKBL_SUSPEND_MIN_PA || stage_pa >= SKBL_SUSPEND_MAX_PA) {
		ret = GAMEOS_ERR_STAGE_RANGE;
		goto fail;
	}

	memset(stage_va, 0, GAMEOS_OFF_NSBL);
	memcpy(stage_va + GAMEOS_OFF_TRAMPOLINE, trampoline_bin, trampoline_bin_len);

	build_l1_table((uint32_t *)(stage_va + GAMEOS_OFF_L1_TABLE), (uint32_t)stage_pa);

	ret = stage_kbl_param(stage_va + GAMEOS_OFF_KBL_PARAM);
	if (ret < 0)
		goto fail;

	uint32_t nsbl_size = 0;
	ret = read_entire_file(
		req->nsbl_path,
		stage_va + GAMEOS_OFF_NSBL,
		GAMEOS_MAX_NSBL_SIZE,
		&nsbl_size);
	if (ret < 0)
		goto fail;

	uint32_t bundle_size = 0;
	if (req->bundle_path[0] != '\0') {
		ret = read_entire_file(
			req->bundle_path,
			stage_va + GAMEOS_OFF_BUNDLE,
			GAMEOS_MAX_BUNDLE_SIZE,
			&bundle_size);
		if (ret < 0)
			goto fail;
	}

	fill_trampoline_header(
		(GameosTrampolineHeader *)(stage_va + GAMEOS_OFF_TRAMP_HDR),
		nsbl_size,
		bundle_size);

	fill_monitor_state(
		(GameosPowerMonitorState *)(stage_va + GAMEOS_OFF_MONITOR_STATE),
		stage_pa);

	ksceKernelDcacheCleanInvalidateRange(stage_va, GAMEOS_BOOT_BUF_SIZE);
	__asm__ volatile("dsb sy" ::: "memory");

	*out_monitor_pa = stage_pa + GAMEOS_OFF_MONITOR_STATE;
	return GAMEOS_OK;

fail:
	release_stage_buf();
	return ret;
}

static int check_profile_installed_kernel(uint32_t profile)
{
	static const char *const common_files[] = {
		"ur0:gameos/appmgr.skprx",
		"ur0:gameos/gameos.skprx",
		"ur0:gameos/gameos_stubs.skprx",
		"ur0:gameos/kd/power.skprx",
		"ur0:gameos/kd/sysmodule_net.skprx",
		"ur0:gameos/us/libnetctl.suprx",
		"ur0:gameos/us/libshellsvc.suprx",
	};

	if (installed_fw_matches_host() < 0)
		return 0;

	const LoaderProfileFiles *pf = &s_profile_files[profile];

	if (!kernel_file_exists(pf->nsbl_path) ||
	    !kernel_file_exists(pf->bundle_path) ||
	    !kernel_file_exists(pf->config_path))
		return 0;

	for (size_t i = 0; i < sizeof(common_files) / sizeof(common_files[0]); i++) {
		if (!kernel_file_exists(common_files[i]))
			return 0;
	}

	const char *net_mod = pf->has_network
		? "ur0:gameos/kd/net_ps.skprx"
		: "ur0:gameos/kd/net_ps_stub.skprx";

	if (!kernel_file_exists(net_mod))
		return 0;

	return 1;
}

int gameosLoaderGetStatus(uint32_t *out_version)
{
	uint32_t state;
	uint32_t ver = GAMEOS_LOADER_VERSION;

	ENTER_SYSCALL(state);
	if (out_version)
		ksceKernelCopyToUser(out_version, &ver, sizeof(ver));
	EXIT_SYSCALL(state);

	return GAMEOS_OK;
}

int gameosLoaderGetRealFwVersion(uint32_t *out_fw)
{
	uint32_t state;

	ENTER_SYSCALL(state);
	int prev_perm   = ksceKernelSetPermission(KERNEL_ACCESS_LEVEL);
	SceUID prev_pid = ksceKernelSetProcessIdToTLS(KERNEL_PID);

	uint32_t fw = detect_real_fw_kernel();

	ksceKernelSetProcessIdToTLS(prev_pid);
	ksceKernelSetPermission(prev_perm);

	if (out_fw)
		ksceKernelCopyToUser(out_fw, &fw, sizeof(fw));
	EXIT_SYSCALL(state);

	return (fw != GAMEOS_FW_UNKNOWN) ? GAMEOS_OK : GAMEOS_ERR_NO_KBL_PARAM;
}

int gameosLoaderCheckProfile(uint32_t profile)
{
	uint32_t state;
	ENTER_SYSCALL(state);

	int ret;
	if (profile >= (uint32_t)GAMEOS_PROFILE_COUNT) {
		ret = GAMEOS_ERR_BAD_PROFILE;
		goto out;
	}

	int prev_perm   = ksceKernelSetPermission(KERNEL_ACCESS_LEVEL);
	SceUID prev_pid = ksceKernelSetProcessIdToTLS(KERNEL_PID);

	ret = check_profile_installed_kernel(profile);

	ksceKernelSetProcessIdToTLS(prev_pid);
	ksceKernelSetPermission(prev_perm);

out:
	EXIT_SYSCALL(state);
	return ret;
}

int gameosLoaderWriteBootCfg(const char *user_self_path)
{
	uint32_t state;
	ENTER_SYSCALL(state);

	int ret;

	if (!user_self_path) {
		ret = GAMEOS_ERR_BAD_PATH;
		goto out;
	}

	char kpath[BOOT_CFG_PATH_MAX];
	memset(kpath, 0, sizeof(kpath));

	SceSSize copied = ksceKernelStrncpyFromUser(kpath, user_self_path, sizeof(kpath));
	if (copied <= 0 || (size_t)copied >= sizeof(kpath)) {
		ret = GAMEOS_ERR_BAD_PATH;
		goto out;
	}

	size_t len = 0;
	while (len < sizeof(kpath) && kpath[len] != '\0') {
		if ((unsigned char)kpath[len] < ASCII_PRINTABLE_MIN) {
			ret = GAMEOS_ERR_BAD_PATH;
			goto out;
		}
		len++;
	}

	if (len == 0 || len + 1 >= sizeof(kpath)) {
		ret = GAMEOS_ERR_BAD_PATH;
		goto out;
	}

	char line[BOOT_CFG_PATH_MAX + 1u];
	memcpy(line, kpath, len);
	line[len] = '\n';

	int prev_perm   = ksceKernelSetPermission(KERNEL_ACCESS_LEVEL);
	SceUID prev_pid = ksceKernelSetProcessIdToTLS(KERNEL_PID);

	SceUID fd = ksceIoOpen(
		GAMEOS_BOOT_CFG_PATH,
		SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC,
		BOOT_CFG_OPEN_MODE);
	if (fd < 0) {
		ret = GAMEOS_ERR_CFG_WRITE;
	} else {
		int written = ksceIoWrite(fd, line, (SceSize)(len + 1u));
		ksceIoClose(fd);
		ksceIoSync("ur0:", 0);
		ret = (written == (int)(len + 1u)) ? GAMEOS_OK : GAMEOS_ERR_CFG_WRITE;
	}

	ksceKernelSetProcessIdToTLS(prev_pid);
	ksceKernelSetPermission(prev_perm);

out:
	EXIT_SYSCALL(state);
	return ret;
}

int gameosLoaderBoot(const GameosBootRequest *user_req)
{
	uint32_t state;
	ENTER_SYSCALL(state);

	int ret;

	if (!user_req) {
		ret = GAMEOS_ERR_NULL_REQ;
		goto out;
	}

	if (g_hook_uid < 0) {
		ret = GAMEOS_ERR_HOOK_INACTIVE;
		goto out;
	}

	GameosBootRequest req;
	memset(&req, 0, sizeof(req));

	ret = ksceKernelCopyFromUser(&req, user_req, sizeof(req));
	if (ret < 0)
		goto out;

	if (req.size != sizeof(req)) {
		ret = GAMEOS_ERR_BAD_REQ_SIZE;
		goto out;
	}

	req.nsbl_path[sizeof(req.nsbl_path) - 1]     = '\0';
	req.bundle_path[sizeof(req.bundle_path) - 1] = '\0';

	int prev_perm   = ksceKernelSetPermission(KERNEL_ACCESS_LEVEL);
	SceUID prev_pid = ksceKernelSetProcessIdToTLS(KERNEL_PID);

	uintptr_t monitor_pa = 0;
	ret = stage_boot_payload(&req, &monitor_pa);

	ksceKernelSetProcessIdToTLS(prev_pid);
	ksceKernelSetPermission(prev_perm);

	if (ret < 0)
		goto out;

	g_monitor_pa = (uint32_t)monitor_pa;
	__asm__ volatile("dmb sy" ::: "memory");
	g_armed = 1;
	__asm__ volatile("dsb sy" ::: "memory");

	ret = kscePowerRequestSoftReset();

out:
	EXIT_SYSCALL(state);
	return ret;
}

static void build_load_state_l1_table(uint32_t *l1, uint32_t stage_pa)
{
	memset(l1, 0, L1_TABLE_SIZE);

	l1[L1_IDX_COMPAT_0]     = PA_COMPAT_0    | DESC_NORMAL_NC_EXEC;
	l1[L1_IDX_COMPAT_1]     = PA_COMPAT_1    | DESC_NORMAL_NC_EXEC;
	l1[L1_IDX_COMPAT_SRAM]  = PA_COMPAT_SRAM | DESC_NORMAL_NC_EXEC;
	l1[L1_IDX_COMPAT_ALIAS] = PA_COMPAT_SRAM | DESC_NORMAL_NC_EXEC;
	l1[L1_IDX_DEVICE_E20]   = DESC_DEVICE_E20;
	l1[stage_pa >> 20]      = stage_pa       | DESC_NORMAL_NC_EXEC;
}

static void capture_stock_rtc_ctx(uint8_t out_ctx[GAMEOS_SS_RTC_CTX_SIZE])
{
	memset(out_ctx, 0, GAMEOS_SS_RTC_CTX_SIZE);

	tai_module_info_t info;
	memset(&info, 0, sizeof(info));
	info.size = sizeof(info);

	if (taiGetModuleInfoForKernel(KERNEL_PID, "SceRtc", &info) < 0 || !info.exports_start)
		return;

	SceKernelModuleInfo kinfo;
	memset(&kinfo, 0, sizeof(kinfo));
	kinfo.size = sizeof(kinfo);

	if (ksceKernelGetModuleInfoByAddr(info.exports_start, &kinfo) < 0)
		return;

	if (!kinfo.segments[1].vaddr)
		return;

	memcpy(out_ctx, kinfo.segments[1].vaddr, GAMEOS_SS_RTC_CTX_SIZE);
}

static int stage_load_state_payload(
	const GameosLoadStateRequest *req,
	uintptr_t *out_monitor_pa)
{
	if (load_state_trampoline_bin_len > TRAMPOLINE_MAX_SIZE ||
	    savestate_bin_len > STAGE_MAX_LOAD_PAYLOAD)
		return GAMEOS_ERR_TRAMPOLINE_SIZE;

	uint32_t host_fw = detect_real_fw_kernel();
	uint32_t host_mm = host_fw & FW_MAJOR_MINOR_MASK;

	if (host_mm != (GAMEOS_FW_360 & FW_MAJOR_MINOR_MASK) &&
	    host_mm != (GAMEOS_FW_365 & FW_MAJOR_MINOR_MASK))
		return GAMEOS_ERR_UNSUPPORTED_FW;

	if ((req->fw_version & FW_MAJOR_MINOR_MASK) != host_mm)
		return GAMEOS_ERR_FW_MISMATCH;

	release_stage_buf();

	g_stage_uid = ksceKernelAllocMemBlock(
		"GameosLoadStage",
		SCE_KERNEL_MEMBLOCK_TYPE_KERNEL_ROOT_PHYCONT_NC_RW,
		STAGE_ALLOC_SIZE,
		NULL);
	if (g_stage_uid < 0)
		return g_stage_uid;

	void *raw_va     = NULL;
	uintptr_t raw_pa = 0;
	int ret;

	ret = ksceKernelGetMemBlockBase(g_stage_uid, &raw_va);
	if (ret < 0)
		goto fail;

	ret = ksceKernelVAtoPA(raw_va, &raw_pa);
	if (ret < 0)
		goto fail;

	uintptr_t stage_pa = (raw_pa + ALIGN_1M_MASK) & ~ALIGN_1M_MASK;
	uint8_t *stage_va  = (uint8_t *)raw_va + (stage_pa - raw_pa);

	if (stage_pa < SKBL_SUSPEND_MIN_PA || stage_pa >= SKBL_SUSPEND_MAX_PA) {
		ret = GAMEOS_ERR_STAGE_RANGE;
		goto fail;
	}

	memset(stage_va, 0, STAGE_OFF_LOAD_PAYLOAD);
	memcpy(stage_va + GAMEOS_OFF_TRAMPOLINE, load_state_trampoline_bin, load_state_trampoline_bin_len);
	memcpy(stage_va + STAGE_OFF_LOAD_PAYLOAD, savestate_bin, savestate_bin_len);

	build_load_state_l1_table((uint32_t *)(stage_va + GAMEOS_OFF_L1_TABLE), (uint32_t)stage_pa);

	const uint8_t *live_kbl = (const uint8_t *)ksceKernelSysrootGetKblParam();
	uint32_t hardware_info  = live_kbl ? *(const uint32_t *)(live_kbl + KBL_OFF_HARDWARE_INFO) : 0u;

	GameosSaveStateArgs *pargs = (GameosSaveStateArgs *)(stage_va + STAGE_OFF_LOAD_ARGS);
	memset(pargs, 0, sizeof(*pargs));
	pargs->mode          = GAMEOS_SS_MODE_LOAD;
	pargs->fw_version    = host_fw;
	pargs->is_dolce      = (uint32_t)(ksceSblAimgrIsGenuineDolce() ? 1u : 0u);
	pargs->hardware_info = hardware_info;
	memcpy(pargs->rel_path, req->rel_path, sizeof(pargs->rel_path));
	pargs->rel_path[sizeof(pargs->rel_path) - 1u] = '\0';
	capture_stock_rtc_ctx(pargs->rtc_ctx);

	GameosLoadTrampHeader *thdr = (GameosLoadTrampHeader *)(stage_va + GAMEOS_OFF_TRAMP_HDR);
	thdr->payload_off  = STAGE_OFF_LOAD_PAYLOAD;
	thdr->payload_size = savestate_bin_len;
	thdr->args_off     = STAGE_OFF_LOAD_ARGS;
	thdr->args_size    = sizeof(GameosSaveStateArgs);
	thdr->go_flag      = 0u;
	for (int i = 0; i < 4; i++)
		thdr->arrived[i] = 0u;

	fill_monitor_state(
		(GameosPowerMonitorState *)(stage_va + GAMEOS_OFF_MONITOR_STATE),
		stage_pa);

	ksceKernelDcacheCleanInvalidateRange(stage_va, GAMEOS_BOOT_BUF_SIZE);
	__asm__ volatile("dsb sy" ::: "memory");

	*out_monitor_pa = stage_pa + GAMEOS_OFF_MONITOR_STATE;
	return GAMEOS_OK;

fail:
	release_stage_buf();
	return ret;
}

int gameosLoaderLoadState(const GameosLoadStateRequest *user_req)
{
	uint32_t state;
	ENTER_SYSCALL(state);

	int ret;

	if (!user_req) {
		ret = GAMEOS_ERR_NULL_REQ;
		goto out;
	}

	if (g_hook_uid < 0) {
		ret = GAMEOS_ERR_HOOK_INACTIVE;
		goto out;
	}

	GameosLoadStateRequest req;
	memset(&req, 0, sizeof(req));

	ret = ksceKernelCopyFromUser(&req, user_req, sizeof(req));
	if (ret < 0)
		goto out;

	if (req.size != sizeof(req)) {
		ret = GAMEOS_ERR_BAD_REQ_SIZE;
		goto out;
	}

	req.rel_path[sizeof(req.rel_path) - 1u] = '\0';
	if (req.rel_path[0] == '\0') {
		ret = GAMEOS_ERR_BAD_PATH;
		goto out;
	}

	int prev_perm   = ksceKernelSetPermission(KERNEL_ACCESS_LEVEL);
	SceUID prev_pid = ksceKernelSetProcessIdToTLS(KERNEL_PID);

	uintptr_t monitor_pa = 0;
	ret = stage_load_state_payload(&req, &monitor_pa);

	ksceKernelSetProcessIdToTLS(prev_pid);
	ksceKernelSetPermission(prev_perm);

	if (ret < 0)
		goto out;

	g_monitor_pa = (uint32_t)monitor_pa;
	__asm__ volatile("dmb sy" ::: "memory");
	g_armed = 1;
	__asm__ volatile("dsb sy" ::: "memory");

	ret = kscePowerRequestSoftReset();

out:
	EXIT_SYSCALL(state);
	return ret;
}

/* ============================================================================
 * Kernel-mode verified atomic savedata restore (slot<N>.sav -> savedata/<TID>)
 * ============================================================================ */

static uint32_t s_crc32_tbl[256];
static int      s_crc32_ready = 0;

static void loader_crc32_init(void)
{
	if (s_crc32_ready)
		return;

	for (uint32_t i = 0u; i < 256u; i++) {
		uint32_t c = i;
		for (int b = 0; b < 8; b++)
			c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
		s_crc32_tbl[i] = c;
	}
	s_crc32_ready = 1;
}

static uint32_t loader_crc32_update(uint32_t crc, const void *data, size_t len)
{
	const uint8_t *p = (const uint8_t *)data;
	for (size_t i = 0; i < len; i++)
		crc = s_crc32_tbl[(crc ^ p[i]) & 0xFFu] ^ (crc >> 8);
	return crc;
}

/* Map archived FAT st_attr / st_mode to valid kernel VFS mode for SceExfatfs */
static SceMode kernel_mode_from_archive(uint32_t st_mode, uint32_t st_attr, int force_writable)
{
	if (st_attr != 0u) {
		switch (st_attr & 7u) {
		case 0u:
		case 2u:
			return 0x00186;
		case 1u:
		case 3u:
			return force_writable ? 0x00186 : 0x10106;
		case 4u:
			return 0x00106;
		case 5u:
			return force_writable ? 0x00106 : 0x00104;
		case 6u:
			return 0x00006;
		case 7u:
			return force_writable ? 0x00006 : 0x00004;
		default:
			break;
		}
	}

	uint32_t low = st_mode & 0x0186u;
	if (low == 0x0004u)
		return force_writable ? 0x00006 : 0x00004;
	if (low == 0x0006u)
		return 0x00006;
	if (low == 0x0104u)
		return force_writable ? 0x00106 : 0x00104;
	if (low == 0x0106u)
		return 0x00106;
	return 0x00186;
}

static int valid_fat_date(const GameosSaveArchiveDate *d)
{
	return d->year >= 1980u && d->year <= 2107u &&
	       d->month >= 1u && d->month <= 12u &&
	       d->day >= 1u && d->day <= 31u &&
	       d->hour <= 23u && d->minute <= 59u && d->second <= 59u;
}

static void fill_sce_date(SceDateTime *dst, const GameosSaveArchiveDate *src)
{
	dst->year        = src->year;
	dst->month       = src->month;
	dst->day         = src->day;
	dst->hour        = src->hour;
	dst->minute      = src->minute;
	dst->second      = src->second;
	dst->microsecond = src->microsecond;
}

static void apply_archived_stat(
	const char                  *path,
	uint32_t                     st_mode,
	uint32_t                     st_attr,
	const GameosSaveArchiveDate *ct,
	const GameosSaveArchiveDate *at,
	const GameosSaveArchiveDate *mt)
{
	SceIoStat st;
	memset(&st, 0, sizeof(st));
	st.st_mode = kernel_mode_from_archive(st_mode, st_attr, 0);

	int bits = SCE_CST_MODE;
	if (ct && valid_fat_date(ct)) {
		fill_sce_date(&st.st_ctime, ct);
		bits |= SCE_CST_CT;
	}
	if (at && valid_fat_date(at)) {
		fill_sce_date(&st.st_atime, at);
		bits |= SCE_CST_AT;
	}
	if (mt && valid_fat_date(mt)) {
		fill_sce_date(&st.st_mtime, mt);
		bits |= SCE_CST_MT;
	}

	int ret = ksceIoChstat(path, &st, bits);
	if (ret < 0 && bits != SCE_CST_MODE)
		(void)ksceIoChstat(path, &st, SCE_CST_MODE);
}

static int validate_savedata_id(const char *tid)
{
	size_t len = 0u;
	while (len < GAMEOS_SS_TITLEID_MAX && tid[len] != '\0') {
		unsigned char c = (unsigned char)tid[len];
		int ok = (c >= 'A' && c <= 'Z') ||
		         (c >= 'a' && c <= 'z') ||
		         (c >= '0' && c <= '9') ||
		         c == '_' || c == '-';
		if (!ok)
			return 0;
		len++;
	}
	return (len >= 1u && len < GAMEOS_SS_TITLEID_MAX);
}

static int validate_sav_path(const char *path)
{
	static const char prefix[] = "ux0:gameos/savestates/";
	size_t plen = sizeof(prefix) - 1u;
	size_t len  = strnlen(path, GAMEOS_SS_PATH_MAX);

	if (len <= plen + 4u || len >= GAMEOS_SS_PATH_MAX)
		return 0;
	if (memcmp(path, prefix, plen) != 0)
		return 0;
	if (memcmp(path + len - 4u, ".sav", 4u) != 0)
		return 0;

	for (size_t i = plen; i < len; i++) {
		if (path[i] == '\\')
			return 0;
		if (path[i] == '.' && i + 1u < len && path[i + 1u] == '.')
			return 0;
	}

	return 1;
}

static int validate_archive_rel_path(const char *rel, size_t len)
{
	if (len == 0u || len >= GAMEOS_SS_SAV_REL_MAX)
		return 0;
	if (rel[0] == '/' || rel[len - 1u] == '/')
		return 0;

	size_t seg_start = 0u;
	for (size_t i = 0u; i <= len; i++) {
		char c = (i < len) ? rel[i] : '/';
		if (i < len && (c == '\0' || c == '\\' || c == ':'))
			return 0;
		if (c == '/') {
			size_t seg_len = i - seg_start;
			if (seg_len == 0u)
				return 0;
			if (seg_len == 1u && rel[seg_start] == '.')
				return 0;
			if (seg_len == 2u && rel[seg_start] == '.' && rel[seg_start + 1u] == '.')
				return 0;
			seg_start = i + 1u;
		}
	}

	return 1;
}

static int loader_read_exact(SceUID fd, void *buf, size_t len, uint32_t *io_crc)
{
	uint8_t *p = (uint8_t *)buf;
	size_t left = len;

	while (left > 0u) {
		int rd = ksceIoRead(fd, p, (SceSize)left);
		if (rd <= 0)
			return (rd < 0) ? rd : GAMEOS_SS_ERR_SAV_TRUNCATED;
		if (io_crc)
			*io_crc = loader_crc32_update(*io_crc, p, (size_t)rd);
		p    += (size_t)rd;
		left -= (size_t)rd;
	}

	return 0;
}

static int loader_write_exact(SceUID fd, const void *buf, size_t len)
{
	const uint8_t *p = (const uint8_t *)buf;
	size_t left = len;

	while (left > 0u) {
		int wr = ksceIoWrite(fd, p, (SceSize)left);
		if (wr <= 0)
			return (wr < 0) ? wr : GAMEOS_SS_ERR_SAV_IO;
		p    += (size_t)wr;
		left -= (size_t)wr;
	}

	return 0;
}

static int loader_remove_file_force(const char *path)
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

static int loader_remove_dir_tree(const char *root_path)
{
	static char        dir_pool[SAV_RM_POOL_BYTES];
	static uint32_t    dir_offs[SAV_RM_MAX_DIRS];
	static SceIoDirent dent;
	static char        child_path[512];

	SceIoStat st;
	if (ksceIoGetstat(root_path, &st) < 0)
		return 0;

	if (!SCE_S_ISDIR(st.st_mode))
		return loader_remove_file_force(root_path);

	size_t root_len = strlen(root_path);
	if (root_len == 0u || root_len + 1u > sizeof(dir_pool))
		return GAMEOS_SS_ERR_SAVEDATA;

	memcpy(dir_pool, root_path, root_len + 1u);
	dir_offs[0] = 0u;
	uint32_t dir_count = 1u;
	uint32_t pool_used = (uint32_t)(root_len + 1u);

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
				if (dir_count < SAV_RM_MAX_DIRS && pool_used + clen <= sizeof(dir_pool)) {
					dir_offs[dir_count++] = pool_used;
					memcpy(&dir_pool[pool_used], child_path, clen);
					pool_used += (uint32_t)clen;
				}
			} else {
				(void)loader_remove_file_force(child_path);
			}
		}

		ksceIoDclose(dfd);
	}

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

typedef struct RestoreDiag {
	const char *step;
	int         ret;
	SceOff      fsize;
	uint32_t    entry_idx;
	char        fail_rel[GAMEOS_SS_SAV_REL_MAX];
} RestoreDiag;

static void write_restore_diag_log(
	const GameosRestoreSaveRequest *req,
	const GameosSaveArchiveHeader  *hdr,
	const RestoreDiag              *diag)
{
	static char buf[640];
	int n = snprintf(
		buf, sizeof(buf),
		"step=%s ret=0x%08x fsize=%u entry=%u\n"
		"magic=0x%08x ver=%u flags=0x%x entries=%u payload=%u crc=0x%08x\n"
		"hdr_tid='%s' req_tid='%s'\n"
		"sav='%s' rel='%s'\n",
		diag->step ? diag->step : "none",
		(unsigned)diag->ret,
		(unsigned)diag->fsize,
		(unsigned)diag->entry_idx,
		(unsigned)hdr->magic,
		(unsigned)hdr->version,
		(unsigned)hdr->flags,
		(unsigned)hdr->entry_count,
		(unsigned)hdr->payload_bytes,
		(unsigned)hdr->payload_crc32,
		hdr->savedata_id,
		req->savedata_id,
		req->sav_path,
		diag->fail_rel);
	if (n <= 0)
		return;
	if (n >= (int)sizeof(buf))
		n = (int)sizeof(buf) - 1;

	SceUID fd = ksceIoOpen(
		RESTORE_DIAG_LOG_PATH,
		SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC,
		BOOT_CFG_OPEN_MODE);
	if (fd >= 0) {
		(void)ksceIoWrite(fd, buf, (SceSize)n);
		ksceIoClose(fd);
		ksceIoSync("ur0:", 0);
	}
}

static int verify_savedata_archive(
	SceUID                   afd,
	const char              *expected_tid,
	GameosSaveArchiveHeader *out_hdr,
	uint8_t                 *chunk_buf,
	size_t                   chunk_sz,
	RestoreDiag             *diag)
{
	SceOff fsize = ksceIoLseek(afd, 0, SCE_SEEK_END);
	diag->fsize = fsize;
	if (fsize < 0) {
		diag->step = "seek_end";
		return (int)fsize;
	}
	if (fsize < (SceOff)sizeof(GameosSaveArchiveHeader)) {
		diag->step = "too_small";
		return GAMEOS_SS_ERR_SAV_TOO_SMALL;
	}

	SceOff seek0 = ksceIoLseek(afd, 0, SCE_SEEK_SET);
	if (seek0 < 0) {
		diag->step = "seek_hdr";
		return (int)seek0;
	}

	int ret = loader_read_exact(afd, out_hdr, sizeof(*out_hdr), NULL);
	if (ret < 0) {
		diag->step = "read_hdr";
		return ret;
	}

	out_hdr->savedata_id[sizeof(out_hdr->savedata_id) - 1u] = '\0';

	if (out_hdr->magic != GAMEOS_SS_SAV_MAGIC) {
		diag->step = "bad_magic";
		return GAMEOS_SS_ERR_BAD_MAGIC;
	}
	if (out_hdr->version != GAMEOS_SS_SAV_VERSION) {
		diag->step = "bad_ver";
		return GAMEOS_SS_ERR_BAD_VERSION;
	}
	if ((out_hdr->flags & GAMEOS_SS_SAV_FLAG_COMPLETE) == 0u) {
		diag->step = "incomplete";
		return GAMEOS_SS_ERR_SAV_INCOMPLETE;
	}
	if (strcmp(out_hdr->savedata_id, expected_tid) != 0) {
		diag->step = "tid_mismatch";
		return GAMEOS_SS_ERR_SAV_TID_MISMATCH;
	}

	/*
	 * Protect PFS savedata from ever being overwritten by a sce_sys-only archive.
	 * Non-PFS titles (tagged GAMEOS_SS_SAV_FLAG_NO_PFS at SAVE time, or where
	 * live savedata also lacks sce_pfs/files.db) are legitimately restored.
	 */
	if ((out_hdr->flags & GAMEOS_SS_SAV_FLAG_HAS_SYS) != 0u &&
	    (out_hdr->flags & GAMEOS_SS_SAV_FLAG_HAS_PFS) == 0u &&
	    (out_hdr->flags & GAMEOS_SS_SAV_FLAG_NO_PFS)  == 0u) {
		static char pfs_probe[192];
		snprintf(pfs_probe, sizeof(pfs_probe), "%s/%s/sce_pfs/files.db",
		         GAMEOS_SS_SAVEDATA_DIR, expected_tid);
		SceIoStat live_pfs;
		if (ksceIoGetstat(pfs_probe, &live_pfs) != ERRNO_ENOENT) {
			diag->step = "missing_pfs";
			return GAMEOS_SS_ERR_SAV_MISSING_PFS;
		}
	}

	if ((uint64_t)fsize != (uint64_t)sizeof(*out_hdr) + out_hdr->payload_bytes) {
		diag->step = "size_mismatch";
		return GAMEOS_SS_ERR_SAV_SIZE_MISMATCH;
	}

	static char rel_buf[GAMEOS_SS_SAV_REL_MAX];
	uint32_t crc      = 0xFFFFFFFFu;
	uint64_t consumed = 0u;

	for (uint32_t i = 0u; i < out_hdr->entry_count; i++) {
		diag->entry_idx = i;
		GameosSaveArchiveEntry rec;
		ret = loader_read_exact(afd, &rec, sizeof(rec), &crc);
		if (ret < 0) {
			diag->step = "read_rec";
			return ret;
		}
		consumed += sizeof(rec);

		if (rec.path_len == 0u || rec.path_len >= sizeof(rel_buf)) {
			diag->step = "bad_path_len";
			return GAMEOS_SS_ERR_SAV_BAD_ENTRY;
		}

		ret = loader_read_exact(afd, rel_buf, rec.path_len, &crc);
		if (ret < 0) {
			diag->step = "read_path";
			return ret;
		}
		rel_buf[rec.path_len] = '\0';
		consumed += rec.path_len;

		if (!validate_archive_rel_path(rel_buf, rec.path_len)) {
			diag->step = "bad_rel_path";
			memcpy(diag->fail_rel, rel_buf, rec.path_len + 1u);
			return GAMEOS_SS_ERR_SAV_BAD_ENTRY;
		}
		if (rec.is_dir != 0u && rec.data_size != 0u) {
			diag->step = "dir_has_data";
			memcpy(diag->fail_rel, rel_buf, rec.path_len + 1u);
			return GAMEOS_SS_ERR_SAV_BAD_ENTRY;
		}

		uint64_t rem = rec.data_size;
		while (rem > 0u) {
			size_t n = (rem > chunk_sz) ? chunk_sz : (size_t)rem;
			ret = loader_read_exact(afd, chunk_buf, n, &crc);
			if (ret < 0) {
				diag->step = "read_data";
				memcpy(diag->fail_rel, rel_buf, rec.path_len + 1u);
				return ret;
			}
			rem      -= n;
			consumed += n;
		}
	}

	if (consumed != out_hdr->payload_bytes) {
		diag->step = "consumed_mismatch";
		return GAMEOS_SS_ERR_SAV_TRUNCATED;
	}
	if ((crc ^ 0xFFFFFFFFu) != out_hdr->payload_crc32) {
		diag->step = "bad_crc";
		return GAMEOS_SS_ERR_BAD_CRC;
	}

	return GAMEOS_OK;
}

static int restore_savedata_kernel(const GameosRestoreSaveRequest *req)
{
	static uint8_t     chunk_buf[SAV_COPY_CHUNK_BYTES];
	static char        rel_buf[GAMEOS_SS_SAV_REL_MAX];
	static char        dst_path[512];
	static char        dst_dir[160];
	static char        new_dir[176];
	static char        bak_dir[176];
	static RestoreDiag diag;

	memset(&diag, 0, sizeof(diag));
	diag.step = "open_sav";

	loader_crc32_init();

	GameosSaveArchiveHeader hdr;
	memset(&hdr, 0, sizeof(hdr));

	SceUID afd = ksceIoOpen(req->sav_path, SCE_O_RDONLY, 0);
	if (afd < 0) {
		diag.ret = afd;
		write_restore_diag_log(req, &hdr, &diag);
		return afd;
	}

	int ret = verify_savedata_archive(
		afd, req->savedata_id, &hdr, chunk_buf, sizeof(chunk_buf), &diag);
	if (ret < 0) {
		ksceIoClose(afd);
		diag.ret = ret;
		write_restore_diag_log(req, &hdr, &diag);
		return ret;
	}

	/* Ensure parent savedata hierarchy exists */
	(void)ksceIoMkdir("ux0:user", KERNEL_FAT_MODE_RW_SYS);
	(void)ksceIoMkdir("ux0:user/00", KERNEL_FAT_MODE_RW_SYS);
	(void)ksceIoMkdir(GAMEOS_SS_SAVEDATA_DIR, KERNEL_FAT_MODE_RW_SYS);

	snprintf(dst_dir, sizeof(dst_dir), "%s/%s",        GAMEOS_SS_SAVEDATA_DIR, req->savedata_id);
	snprintf(new_dir, sizeof(new_dir), "%s/%s_GOSNEW", GAMEOS_SS_SAVEDATA_DIR, req->savedata_id);
	snprintf(bak_dir, sizeof(bak_dir), "%s/%s_GOSBAK", GAMEOS_SS_SAVEDATA_DIR, req->savedata_id);

	/* Extract cleanly into <TID>_GOSNEW without touching live savedata */
	(void)loader_remove_dir_tree(new_dir);

	SceMode root_create_mode = kernel_mode_from_archive(hdr.root_mode, hdr.root_attr, 1);
	ret = ksceIoMkdir(new_dir, root_create_mode);
	if (ret < 0 && ret != ERRNO_EEXIST) {
		ksceIoClose(afd);
		diag.step = "mkdir_new";
		diag.ret  = ret;
		write_restore_diag_log(req, &hdr, &diag);
		return ret;
	}

	SceOff seek_pay = ksceIoLseek(afd, (SceOff)sizeof(hdr), SCE_SEEK_SET);
	if (seek_pay < 0) {
		ksceIoClose(afd);
		(void)loader_remove_dir_tree(new_dir);
		diag.step = "seek_payload";
		diag.ret  = (int)seek_pay;
		write_restore_diag_log(req, &hdr, &diag);
		return (int)seek_pay;
	}

	ret = GAMEOS_OK;
	for (uint32_t i = 0u; i < hdr.entry_count; i++) {
		diag.entry_idx = i;
		GameosSaveArchiveEntry rec;
		ret = loader_read_exact(afd, &rec, sizeof(rec), NULL);
		if (ret < 0) {
			diag.step = "extract_rec";
			break;
		}

		ret = loader_read_exact(afd, rel_buf, rec.path_len, NULL);
		if (ret < 0) {
			diag.step = "extract_path";
			break;
		}
		rel_buf[rec.path_len] = '\0';

		int pn = snprintf(dst_path, sizeof(dst_path), "%s/%s", new_dir, rel_buf);
		if (pn <= 0 || (size_t)pn >= sizeof(dst_path)) {
			diag.step = "dst_path_len";
			ret = GAMEOS_SS_ERR_SAV_IO;
			break;
		}

		SceMode create_mode = kernel_mode_from_archive(rec.st_mode, rec.st_attr, 1);

		if (rec.is_dir != 0u) {
			int mk = ksceIoMkdir(dst_path, create_mode);
			if (mk < 0 && mk != ERRNO_EEXIST) {
				diag.step = "mkdir_entry";
				memcpy(diag.fail_rel, rel_buf, rec.path_len + 1u);
				ret = mk;
				break;
			}
		} else {
			SceUID dfd = ksceIoOpen(
				dst_path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, create_mode);
			if (dfd < 0) {
				diag.step = "open_dst";
				memcpy(diag.fail_rel, rel_buf, rec.path_len + 1u);
				ret = dfd;
				break;
			}

			uint64_t rem = rec.data_size;
			while (rem > 0u) {
				size_t n = (rem > sizeof(chunk_buf)) ? sizeof(chunk_buf) : (size_t)rem;
				ret = loader_read_exact(afd, chunk_buf, n, NULL);
				if (ret < 0) {
					diag.step = "extract_read";
					memcpy(diag.fail_rel, rel_buf, rec.path_len + 1u);
					break;
				}
				ret = loader_write_exact(dfd, chunk_buf, n);
				if (ret < 0) {
					diag.step = "extract_write";
					memcpy(diag.fail_rel, rel_buf, rec.path_len + 1u);
					break;
				}
				rem -= n;
			}

			ksceIoClose(dfd);
			if (ret < 0)
				break;

			/* Apply final FAT mode (including RO 0x04) & timestamps after close */
			apply_archived_stat(
				dst_path, rec.st_mode, rec.st_attr,
				&rec.ctime, &rec.atime, &rec.mtime);
		}
	}

	/* Second quick pass: apply final directory timestamps and modes (after child writes) */
	if (ret == 0 && ksceIoLseek(afd, (SceOff)sizeof(hdr), SCE_SEEK_SET) >= 0) {
		for (uint32_t i = 0u; i < hdr.entry_count; i++) {
			GameosSaveArchiveEntry rec;
			if (loader_read_exact(afd, &rec, sizeof(rec), NULL) < 0)
				break;
			if (loader_read_exact(afd, rel_buf, rec.path_len, NULL) < 0)
				break;
			rel_buf[rec.path_len] = '\0';

			if (rec.is_dir != 0u) {
				int pn = snprintf(dst_path, sizeof(dst_path), "%s/%s", new_dir, rel_buf);
				if (pn > 0 && (size_t)pn < sizeof(dst_path))
					apply_archived_stat(
						dst_path, rec.st_mode, rec.st_attr,
						&rec.ctime, &rec.atime, &rec.mtime);
			} else if (rec.data_size > 0u) {
				if (ksceIoLseek(afd, (SceOff)rec.data_size, SCE_SEEK_CUR) < 0)
					break;
			}
		}
	}

	ksceIoClose(afd);

	if (ret < 0) {
		(void)loader_remove_dir_tree(new_dir);
		diag.ret = ret;
		write_restore_diag_log(req, &hdr, &diag);
		return ret;
	}

	/* Apply root directory permissions */
	apply_archived_stat(new_dir, hdr.root_mode, hdr.root_attr, NULL, NULL, NULL);

	/* Atomic directory swap with automatic rollback */
	(void)loader_remove_dir_tree(bak_dir);

	SceIoStat live_st;
	int had_live = (ksceIoGetstat(dst_dir, &live_st) >= 0) ? 1 : 0;

	if (had_live) {
		ret = ksceIoRename(dst_dir, bak_dir);
		if (ret < 0) {
			SceIoStat unlock_st;
			memset(&unlock_st, 0, sizeof(unlock_st));
			unlock_st.st_mode = KERNEL_FAT_MODE_RW_SYS;
			(void)ksceIoChstat(dst_dir, &unlock_st, SCE_CST_MODE);
			ret = ksceIoRename(dst_dir, bak_dir);
		}
		if (ret < 0) {
			(void)loader_remove_dir_tree(new_dir);
			diag.step = "rename_bak";
			diag.ret  = ret;
			write_restore_diag_log(req, &hdr, &diag);
			return ret;
		}
	}

	ret = ksceIoRename(new_dir, dst_dir);
	if (ret < 0) {
		if (had_live)
			(void)ksceIoRename(bak_dir, dst_dir);
		(void)loader_remove_dir_tree(new_dir);
		diag.step = "rename_dst";
		diag.ret  = ret;
		write_restore_diag_log(req, &hdr, &diag);
		return ret;
	}

	if (had_live)
		(void)loader_remove_dir_tree(bak_dir);

	ksceIoSync("ux0:", 0);
	return GAMEOS_OK;
}

int gameosLoaderRestoreSavedata(const GameosRestoreSaveRequest *user_req)
{
	uint32_t state;
	ENTER_SYSCALL(state);

	int ret;

	if (!user_req) {
		ret = GAMEOS_ERR_NULL_REQ;
		goto out;
	}

	GameosRestoreSaveRequest req;
	memset(&req, 0, sizeof(req));

	ret = ksceKernelCopyFromUser(&req, user_req, sizeof(req));
	if (ret < 0)
		goto out;

	if (req.size != sizeof(req)) {
		ret = GAMEOS_ERR_BAD_REQ_SIZE;
		goto out;
	}

	req.sav_path[sizeof(req.sav_path) - 1u]       = '\0';
	req.savedata_id[sizeof(req.savedata_id) - 1u] = '\0';

	if (!validate_sav_path(req.sav_path) || !validate_savedata_id(req.savedata_id)) {
		ret = GAMEOS_ERR_BAD_PATH;
		goto out;
	}

	int prev_perm   = ksceKernelSetPermission(KERNEL_ACCESS_LEVEL);
	SceUID prev_pid = ksceKernelSetProcessIdToTLS(KERNEL_PID);

	ret = restore_savedata_kernel(&req);

	ksceKernelSetProcessIdToTLS(prev_pid);
	ksceKernelSetPermission(prev_perm);

out:
	EXIT_SYSCALL(state);
	return ret;
}

int _start(SceSize argc, const void *args) __attribute__((weak, alias("module_start")));

int module_start(SceSize argc, const void *args)
{
	(void)argc;
	(void)args;

	g_hook_uid = taiHookFunctionExportForKernel(
		KERNEL_PID,
		&g_hook_ref,
		"SceSyscon",
		NID_LIB_SYSCON_DRIVER,
		NID_SYSCON_WRITE_SCRATCHPAD,
		hook_syscon_write_scratchpad);

	return SCE_KERNEL_START_SUCCESS;
}

int module_stop(SceSize argc, const void *args)
{
	(void)argc;
	(void)args;

	release_stage_buf();

	if (g_hook_uid >= 0) {
		taiHookReleaseForKernel(g_hook_uid, g_hook_ref);
		g_hook_uid = INVALID_UID;
	}

	return SCE_KERNEL_STOP_SUCCESS;
}
