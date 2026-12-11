/* SPDX-License-Identifier: GPL-3.0-or-later */

#include <stdint.h>
#include <string.h>
#include <psp2kern/io/fcntl.h>
#include <psp2kern/io/stat.h>
#include <psp2kern/kernel/cpu.h>
#include <psp2kern/kernel/modulemgr.h>
#include <psp2kern/kernel/sysmem.h>
#include <psp2kern/kernel/sysroot.h>
#include <psp2kern/kernel/threadmgr.h>
#include <psp2kern/power.h>
#include <taihen.h>

#include "../../include/gameos_shared.h"
#include "../../build/trampoline_bin.h"

#define GAMEOS_LOADER_VERSION			0x00010200u

/* kernel thread access level & FATFS class-0 RW mode (user + kernel RW) */
#define KERNEL_ACCESS_LEVEL				0x80
#define BOOT_CFG_OPEN_MODE				0x186
#define BOOT_CFG_PATH_MAX				256u
#define FW_TARGET_BUF_MAX				16u
#define ASCII_PRINTABLE_MIN				0x20u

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
#define PA_COMPAT_SRAM					0x1F000000u
#define PA_KBL_PARAM_SECTION			0x40200000u
#define L1_IDX_COMPAT_SRAM				0x1F0u
#define L1_IDX_COMPAT_ALIAS				0x800u
#define L1_IDX_DEVICE_E20				0xE20u
#define L1_IDX_KBL_PARAM				0x402u
#define NSKBL_WINDOW_SECTIONS			16u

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
