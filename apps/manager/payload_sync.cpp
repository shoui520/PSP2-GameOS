// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * GameOS Manager firmware payload synchronization and installation
 *
 * Copyright (C) 2026 shoui520
 */

#include "payload_sync.h"

extern "C" {
#include "../../include/gameos_shared.h"
}

#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/modulemgr.h>
#include <paf/compress/decompress.h>
#include <paf/std/stdio.h>
#include <paf/std/stdlib.h>
#include <paf/std/string.h>

#define UR0_DIR					"ur0:gameos"
#define UR0_TAI_DIR				"ur0:tai"
#define UR0_LOADER_PATH			"ur0:tai/gameos_loader.skprx"
#define APP_LOADER_PATH			"app0:data/gameos_loader.skprx"
#define COPY_BUF_SZ				(64u * 1024u)

/* ARM MOVW r12, #imm instruction pattern for resolved kernel import stubs */
#define ARM_MOVW_R12_MASK		0xFFF0F000u
#define ARM_MOVW_R12_OPCODE		0xE300C000u

/* unspoofable SceLibKernel SceModuleInfo fingerprints & layout */
#define FW_MAJOR_MINOR_MASK		0xFFFF0000u
#define FW_360_MM				0x03600000u
#define FW_365_MM				0x03650000u
#define FW_368_MM				0x03680000u
#define FW_374_MM				0x03740000u
#define LIBKERNEL_FP_360_CEX	0xF9C9C52Fu
#define LIBKERNEL_FP_365_CEX	0x016A1B6Fu
#define LIBKERNEL_FP_368_CEX	0x89253458u
#define LIBKERNEL_FP_374_CEX	0xC1D3CF03u
#define MODINFO_SIZE_MIN		0x5Cu
#define MODINFO_VER_101			0x0101u
#define MODINFO_OFF_NAME		0x04u
#define MODINFO_OFF_LIBENT_TOP	0x24u
#define MODINFO_OFF_LIBENT_BTM	0x28u
#define MODINFO_OFF_LIBSTUB_TOP	0x2Cu
#define MODINFO_OFF_LIBSTUB_BTM	0x30u
#define MODINFO_OFF_FINGERPRINT	0x34u
#define SELF_OFF_APPINFO		0x38u
#define SELF_APPINFO_OFF_VER	0x10u
#define SELF_APPINFO_VER_SHIFT	16u
#define SELF_HDR_PROBE_SZ		256u
#define FW_VERSION_MIN			0x01000000u
#define FW_VERSION_MAX			0x09990000u
#define MODULE_LIST_MAX			64u

/* SELF header offsets and bounds for taihen.skprx patching */
enum {
	TAIHEN_MIN_SIZE       = 0x1000,
	TAIHEN_MAX_SIZE       = 256 * 1024,
	TAIHEN_MAX_SEG0_SIZE  = 512 * 1024,
	TAIHEN_ALIGN_MASK     = 0x0F,

	SELF_ATTR_FSELF       = 0x80,
	SELF_OFF_FILE_SIZE    = 0x20,
	SELF_OFF_ELF          = 0x40,
	SELF_OFF_PHDR         = 0x48,
	SELF_OFF_SEC          = 0x58,
	ELF_OFF_PHNUM         = 0x2C,
	ELF_MAX_SEGS          = 8,
	PT_LOAD               = 1,
	PHDR_OFF_TYPE         = 0x00,
	PHDR_OFF_FILESZ       = 0x10,
	PHDR_ENTRY_SIZE       = 0x20,
	SEC_OFF_OFFSET        = 0x00,
	SEC_OFF_SIZE          = 0x08,
	SEC_OFF_COMP          = 0x10,
	SEC_ENTRY_SIZE        = 0x20,
	SELF_COMP_NONE        = 1,
	SELF_COMP_ZLIB        = 2,
};

enum {
	TAIHEN_OK             =  0,
	TAIHEN_ERR_STAT       = -1,
	TAIHEN_ERR_BAD_SIZE   = -2,
	TAIHEN_ERR_NO_MEM     = -3,
	TAIHEN_ERR_SHORT_READ = -4,
	TAIHEN_ERR_NOT_FSELF  = -5,
	TAIHEN_ERR_BAD_HEADER = -6,
	TAIHEN_ERR_BAD_SEG    = -7,
	TAIHEN_ERR_SEG_ALLOC  = -8,
	TAIHEN_ERR_DECOMPRESS = -9,
	TAIHEN_ERR_BAD_COMP   = -10,
	TAIHEN_ERR_NO_PATTERN = -11,
	TAIHEN_ERR_WRITE      = -12,
};

/* firmware-specific payload files installed from app0:data/fw360/ or fw365/ */
static const char *const s_fw_payload_files[] = {
	"nsbl.bin",
	"nsbl_net.bin",
	"boot_bundle.bin",
	"boot_bundle_venezia.bin",
	"boot_bundle_net.bin",
	"boot_bundle_venezia_net.bin",
	"appmgr.skprx",
	"gameos.skprx",
	"gameos_stubs.skprx",
	"kd/clockgen.skprx",
	"kd/idstorage.skprx",
	"kd/ctrl.skprx",
	"kd/touch.skprx",
	"kd/motion.skprx",
	"kd/codec_cx.skprx",
	"kd/codec.skprx",
	"kd/audio.skprx",
	"kd/hpremote.skprx",
	"kd/power.skprx",
	"kd/post_ss_mgr.skprx",
	"kd/regmgr.skprx",
	"kd/vnz_wrapper.skprx",
	"kd/error.skprx",
	"kd/npdrm.skprx",
	"kd/ulobjmgr.skprx",
	"kd/avcodec.skprx",
	"kd/ngs.skprx",
	"kd/gpu_es4.skprx",
	"kd/gpuinit_es4.skprx",
	"kd/av_config.skprx",
	"kd/fios2.skprx",
	"kd/pfsmgr.skprx",
	"kd/net_ps.skprx",
	"kd/sysmodule.skprx",
	"kd/sysmodule_net.skprx",
	"kd/vshbridge.skprx",
	"us/libnetctl.suprx",
	"us/libshellsvc.suprx",
};

/* firmware-independent payload files installed from app0:data/ (CEX only) */
static const char *const s_shared_payload_files[] = {
	"psp2config.txt",
	"psp2cfg_n.txt",
	"kd/net_ps_stub.skprx",
};

/* TOOL-specific firmware payload files installed from app0:data/fw360/ or fw365/ */
static const char *const s_tool_fw_payload_files[] = {
	"nsbl_tool.bin",
	"boot_bundle_tool.bin",
	"boot_bundle_tool_venezia.bin",
	"boot_bundle_tool_net.bin",
	"boot_bundle_tool_venezia_net.bin",
	"psp2cfg_t.txt",
	"appmgr.skprx",
	"gameos.skprx",
	"gameos_stubs_t.skprx",
	"kd/av_config.skprx",
	"kd/coredump.skprx",
	"kd/power.skprx",
	"kd/sysmodule_net.skprx",
	"us/libnetctl.suprx",
	"us/libshellsvc.suprx",
};

static const char *const s_tool_bundle_paths[GAMEOS_PROFILE_COUNT] = {
	GAMEOS_BUNDLE_TOOL_DEFAULT_PATH,
	GAMEOS_BUNDLE_TOOL_VENEZIA_PATH,
	GAMEOS_BUNDLE_TOOL_NET_PATH,
	GAMEOS_BUNDLE_TOOL_VENEZIA_NET_PATH,
};

struct ProfileSpec {
	const wchar_t *short_label;
	const wchar_t *menu_label;
	const wchar_t *full_label;
	const char    *nsbl_path;
	const char    *bundle_path;
	const char    *config_path;
	int            needs_network;
};

static const ProfileSpec s_profile_specs[GAMEOS_PROFILE_COUNT] = {
	{
		L"Default",
		L"Default (482 MiB)",
		L"Default (482 MiB Main)",
		GAMEOS_NSBL_DEFAULT_PATH,
		GAMEOS_BUNDLE_DEFAULT_PATH,
		UR0_DIR "/psp2config.txt",
		0,
	},
	{
		L"Venezia",
		L"Venezia (457 MiB)",
		L"Venezia (457 MiB Main, 26 MiB PhyCont)",
		GAMEOS_NSBL_DEFAULT_PATH,
		GAMEOS_BUNDLE_VENEZIA_PATH,
		UR0_DIR "/psp2config.txt",
		0,
	},
	{
		L"Networking",
		L"Networking (480 MiB)",
		L"Networking (480 MiB Main, SceNetPs)",
		GAMEOS_NSBL_NET_PATH,
		GAMEOS_BUNDLE_NET_PATH,
		UR0_DIR "/psp2cfg_n.txt",
		1,
	},
	{
		L"Venezia + Net",
		L"Venezia + Networking (455 MiB)",
		L"Venezia + Networking (455 MiB Main)",
		GAMEOS_NSBL_NET_PATH,
		GAMEOS_BUNDLE_VENEZIA_NET_PATH,
		UR0_DIR "/psp2cfg_n.txt",
		1,
	},
};

const wchar_t *gameos_profile_short_label(GameosProfile profile)
{
	if ((unsigned)profile >= (unsigned)GAMEOS_PROFILE_COUNT)
		profile = GAMEOS_PROFILE_DEFAULT;
	return s_profile_specs[profile].short_label;
}

const wchar_t *gameos_profile_menu_label(GameosProfile profile)
{
	if ((unsigned)profile >= (unsigned)GAMEOS_PROFILE_COUNT)
		profile = GAMEOS_PROFILE_DEFAULT;
	return s_profile_specs[profile].menu_label;
}

const wchar_t *gameos_profile_full_label(GameosProfile profile)
{
	if ((unsigned)profile >= (unsigned)GAMEOS_PROFILE_COUNT)
		profile = GAMEOS_PROFILE_DEFAULT;
	return s_profile_specs[profile].full_label;
}

#define NUM_FW_PAYLOADS			((int)(sizeof(s_fw_payload_files) / sizeof(s_fw_payload_files[0])))
#define NUM_SHARED_PAYLOADS		((int)(sizeof(s_shared_payload_files) / sizeof(s_shared_payload_files[0])))
#define NUM_TOOL_FW_PAYLOADS	((int)(sizeof(s_tool_fw_payload_files) / sizeof(s_tool_fw_payload_files[0])))
#define NUM_PAYLOADS			(NUM_FW_PAYLOADS + NUM_SHARED_PAYLOADS)

static uint16_t rd16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
	return (uint32_t)p[0]        | ((uint32_t)p[1] << 8) |
	      ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const uint8_t *p)
{
	return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

static void wr64(uint8_t *p, uint64_t v)
{
	for (int i = 0; i < 8; i++)
		p[i] = (uint8_t)((v >> (i * 8)) & 0xFFu);
}

static int is_stub_fn_linked(const void *fn)
{
	const uint32_t *insns = (const uint32_t *)((uintptr_t)fn & ~1u);
	return (insns[0] & ARM_MOVW_R12_MASK) == ARM_MOVW_R12_OPCODE;
}

static int is_loader_stub_linked(void)
{
	return is_stub_fn_linked((const void *)gameosLoaderGetStatus);
}

/* Layer 2: read SceLibKernel's in-memory SceModuleInfo.fingerprint (unspoofable) */
static uint32_t detect_fw_from_libkernel_fp(void)
{
	SceUID uids[MODULE_LIST_MAX];
	SceSize count = MODULE_LIST_MAX;

	if (sceKernelGetModuleList(0xFF, uids, &count) < 0)
		return GAMEOS_FW_UNKNOWN;

	static const char target_name[] = "SceLibKernel";

	for (SceSize i = 0; i < count; i++) {
		SceKernelModuleInfo info;
		sce_paf_memset(&info, 0, sizeof(info));
		info.size = sizeof(info);

		if (sceKernelGetModuleInfo(uids[i], &info) < 0)
			continue;
		if (sce_paf_strcmp(info.module_name, target_name) != 0)
			continue;

		const uint8_t *seg0 = (const uint8_t *)info.segments[0].vaddr;
		uint32_t memsz      = info.segments[0].memsz;
		if (!seg0 || memsz < MODINFO_SIZE_MIN)
			return GAMEOS_FW_UNKNOWN;

		for (uint32_t off = 0; off + MODINFO_SIZE_MIN <= memsz; off += 4u) {
			if (rd16(seg0 + off) != 0u || rd16(seg0 + off + 2u) != MODINFO_VER_101)
				continue;
			if (sce_paf_memcmp(seg0 + off + MODINFO_OFF_NAME, target_name, sizeof(target_name)) != 0)
				continue;

			uint32_t ent_top  = rd32(seg0 + off + MODINFO_OFF_LIBENT_TOP);
			uint32_t ent_btm  = rd32(seg0 + off + MODINFO_OFF_LIBENT_BTM);
			uint32_t stub_top = rd32(seg0 + off + MODINFO_OFF_LIBSTUB_TOP);
			uint32_t stub_btm = rd32(seg0 + off + MODINFO_OFF_LIBSTUB_BTM);
			if (!(ent_top < ent_btm && ent_btm <= memsz &&
			      stub_top <= stub_btm && stub_btm <= memsz))
				continue;

			uint32_t fp = rd32(seg0 + off + MODINFO_OFF_FINGERPRINT);
			if (fp == LIBKERNEL_FP_360_CEX)
				return GAMEOS_FW_360;
			if (fp == LIBKERNEL_FP_365_CEX)
				return GAMEOS_FW_365;
			if (fp == LIBKERNEL_FP_368_CEX)
				return FW_368_MM;
			if (fp == LIBKERNEL_FP_374_CEX)
				return FW_374_MM;
			return GAMEOS_FW_UNKNOWN;
		}
		break;
	}

	return GAMEOS_FW_UNKNOWN;
}

/* Layer 3: read plaintext SceAppInfo.version from a signed OS SELF on flash */
static uint32_t detect_fw_from_flash_self(void)
{
	static const char *const probes[] = {
		"vs0:sys/external/libshellsvc.suprx",
		"os0:us/libkernel.suprx",
		"os0:kd/sysmem.skprx",
	};

	uint8_t hdr[SELF_HDR_PROBE_SZ];

	for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); i++) {
		SceUID fd = sceIoOpen(probes[i], SCE_O_RDONLY, 0);
		if (fd < 0)
			continue;

		int n = sceIoRead(fd, hdr, sizeof(hdr));
		sceIoClose(fd);
		if (n < 0x60 || sce_paf_memcmp(hdr, "SCE\0", 4) != 0)
			continue;

		uint64_t appinfo_off = rd64(hdr + SELF_OFF_APPINFO);
		if (appinfo_off + 0x18u > (uint64_t)n)
			continue;

		uint64_t app_ver = rd64(hdr + (uint32_t)appinfo_off + SELF_APPINFO_OFF_VER);
		uint32_t fw_mm   = (uint32_t)(app_ver >> SELF_APPINFO_VER_SHIFT) & FW_MAJOR_MINOR_MASK;
		if (fw_mm >= FW_VERSION_MIN && fw_mm <= FW_VERSION_MAX)
			return fw_mm;
	}

	return GAMEOS_FW_UNKNOWN;
}

static int detect_is_tool_unit(void)
{
	/* Layer 1: kernel SceSblAIMgrForDriver::ksceSblAimgrIsTool() */
	if (is_stub_fn_linked((const void *)gameosLoaderGetUnitType)) {
		uint32_t is_tool = 0;
		if (gameosLoaderGetUnitType(&is_tool) == GAMEOS_OK)
			return is_tool ? 1 : 0;
	}

	/* Layer 2: TOOL-only modules on read-only os0:/vs0: flash (absent on all CEX) */
	SceIoStat st;
	if (sceIoGetstat("os0:kd/deci4p_dfmgr.skprx", &st) >= 0)
		return 1;
	if (sceIoGetstat("vs0:sys/external/librazorhud_es4.suprx", &st) >= 0)
		return 1;

	return 0;
}

int gameos_is_tool(void)
{
	static int s_cached = -1;
	if (s_cached < 0)
		s_cached = detect_is_tool_unit();
	return s_cached;
}

static void populate_fw_info(GameosFwInfo *out, uint32_t raw_fw, const char *source)
{
	out->raw_fw  = raw_fw;
	out->is_tool = gameos_is_tool();
	sce_paf_snprintf(out->source, sizeof(out->source), "%s", source);

	uint32_t mm = raw_fw & FW_MAJOR_MINOR_MASK;
	if (mm == 0u) {
		sce_paf_snprintf(out->fw_tag, sizeof(out->fw_tag), "unknown");
		return;
	}

	unsigned maj = ((raw_fw >> 28) & 0xFu) * 10u + ((raw_fw >> 24) & 0xFu);
	unsigned min = ((raw_fw >> 20) & 0xFu) * 10u + ((raw_fw >> 16) & 0xFu);
	sce_paf_snprintf(out->fw_tag, sizeof(out->fw_tag), "%u.%02u", maj, min);

	if (mm == FW_360_MM) {
		out->supported = 1;
		sce_paf_snprintf(out->data_subdir, sizeof(out->data_subdir), "fw360");
	} else if (mm == FW_365_MM) {
		out->supported = 1;
		sce_paf_snprintf(out->data_subdir, sizeof(out->data_subdir), "fw365");
	}
}

void gameos_detect_real_fw(GameosFwInfo *out)
{
	if (!out)
		return;

	sce_paf_memset(out, 0, sizeof(*out));

	/* Layer 1: kernel SceSysmem module_nid + SceKblParam->current_fw_version */
	if (is_stub_fn_linked((const void *)gameosLoaderGetRealFwVersion)) {
		uint32_t kfw = GAMEOS_FW_UNKNOWN;
		if (gameosLoaderGetRealFwVersion(&kfw) == GAMEOS_OK && kfw != GAMEOS_FW_UNKNOWN) {
			populate_fw_info(out, kfw, "kernel");
			return;
		}
	}

	/* Layer 2: in-process SceLibKernel SceModuleInfo.fingerprint */
	uint32_t fp_fw = detect_fw_from_libkernel_fp();
	if (fp_fw != GAMEOS_FW_UNKNOWN) {
		populate_fw_info(out, fp_fw, "libkernel");
		return;
	}

	/* Layer 3: plaintext SceAppInfo.version from signed OS SELF on flash */
	uint32_t self_fw = detect_fw_from_flash_self();
	if (self_fw != GAMEOS_FW_UNKNOWN) {
		populate_fw_info(out, self_fw, "self");
		return;
	}

	populate_fw_info(out, GAMEOS_FW_UNKNOWN, "unknown");
}

void gameos_query_loader_status(GameosLoaderStatus *out)
{
	if (!out)
		return;

	sce_paf_memset(out, 0, sizeof(*out));
	out->status_ret  = SYNC_ERR_LOADER_INACTIVE;
	out->stub_linked = is_loader_stub_linked();

	if (out->stub_linked)
		out->status_ret = gameosLoaderGetStatus(&out->loader_version);
}

static int copy_file(const char *src, const char *dst, uint8_t *copy_buf, size_t copy_buf_sz)
{
	SceUID in = sceIoOpen(src, SCE_O_RDONLY, 0);
	if (in < 0)
		return in;

	SceUID out = sceIoOpen(dst, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
	if (out < 0) {
		sceIoClose(in);
		return out;
	}

	int total = 0;
	for (;;) {
		int r = sceIoRead(in, copy_buf, copy_buf_sz);
		if (r < 0) {
			total = r;
			break;
		}
		if (r == 0)
			break;

		int w = sceIoWrite(out, copy_buf, r);
		if (w != r) {
			total = (w < 0) ? w : SYNC_ERR_IO;
			break;
		}
		total += w;
	}

	sceIoClose(out);
	sceIoClose(in);
	return total;
}

static int read_small_text(const char *path, char *buf, size_t buf_sz)
{
	SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
	if (fd < 0)
		return fd;

	int n = sceIoRead(fd, buf, buf_sz - 1);
	sceIoClose(fd);
	if (n < 0)
		return n;

	buf[n] = '\0';
	return n;
}

static int write_text_file(const char *path, const char *text)
{
	SceUID fd = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
	if (fd < 0)
		return fd;

	int len = (int)sce_paf_strlen(text);
	int w   = sceIoWrite(fd, text, len);
	sceIoClose(fd);

	if (w == len)
		return SYNC_OK;
	return (w < 0) ? w : SYNC_ERR_IO;
}

static int slice_contains_ascii_ci(const char *start, const char *end, const char *needle)
{
	size_t nlen = sce_paf_strlen(needle);
	if (!start || !end || nlen == 0u || (size_t)(end - start) < nlen)
		return 0;

	for (const char *h = start; h <= end - nlen; h++) {
		size_t i = 0;
		while (i < nlen) {
			char ca = (h[i] >= 'A' && h[i] <= 'Z') ? (char)(h[i] + ('a' - 'A')) : h[i];
			char cb = (needle[i] >= 'A' && needle[i] <= 'Z') ? (char)(needle[i] + ('a' - 'A')) : needle[i];
			if (ca != cb)
				break;
			i++;
		}
		if (i == nlen)
			return 1;
	}

	return 0;
}

/* Comment out redundant built-in plugins (CapUnlocker, fd_fix) on upgrade */
static void sanitize_existing_gameos_tai_config(void)
{
	char existing[2048];
	int len = read_small_text(UR0_DIR "/tai.txt", existing, sizeof(existing));
	if (len <= 0)
		return;

	char   out[2048];
	size_t out_pos = 0;
	int    changed = 0;
	size_t pos     = 0;

	while (pos < (size_t)len) {
		size_t ls = pos;
		size_t le = pos;
		while (le < (size_t)len && existing[le] != '\n')
			le++;
		size_t next = (le < (size_t)len && existing[le] == '\n') ? (le + 1u) : le;

		const char *p = existing + ls;
		const char *e = existing + le;
		if (e > p && e[-1] == '\r')
			e--;
		while (p < e && (*p == ' ' || *p == '\t'))
			p++;

		int comment_out = 0;
		if (p < e && *p != '#' && *p != '*') {
			if (slice_contains_ascii_ci(p, e, "capunlocker.skprx") ||
			    slice_contains_ascii_ci(p, e, "fd_fix.skprx"))
				comment_out = 1;
		}

		size_t line_len = next - ls;
		if (comment_out) {
			if (out_pos + 2u + line_len + 1u > sizeof(out))
				return;
			out[out_pos++] = '#';
			out[out_pos++] = ' ';
			changed = 1;
		} else if (out_pos + line_len + 1u > sizeof(out)) {
			return;
		}

		sce_paf_memcpy(out + out_pos, existing + ls, line_len);
		out_pos += line_len;
		pos      = next;
	}

	if (!changed)
		return;

	out[out_pos] = '\0';
	write_text_file(UR0_DIR "/tai.txt", out);
}

static void ensure_gameos_tai_config(void)
{
	/*
	 * GameOS natively unlocks CPU3, thread attributes, and ForVM/ForMono
	 * threadmgr calls in threadmgr.skprx and preserves open FDs across
	 * suspend/resume in iofilemgr.skprx, so only kubridge.skprx is
	 * auto-inherited into ur0:gameos/tai.txt.
	 */
	static const char *const default_plugins[] = {
		"ur0:tai/kubridge.skprx",
	};

	SceIoStat st;
	if (sceIoGetstat(UR0_DIR "/tai.txt", &st) >= 0) {
		sanitize_existing_gameos_tai_config();
		return;
	}

	char cfg[512];
	int pos = sce_paf_snprintf(
		cfg, sizeof(cfg),
		"# PS Vita GameOS isolated taiHEN config\n"
		"*KERNEL\n");

	for (size_t i = 0; i < sizeof(default_plugins) / sizeof(default_plugins[0]); i++) {
		if (sceIoGetstat(default_plugins[i], &st) < 0)
			continue;

		pos += sce_paf_snprintf(
			cfg + pos, sizeof(cfg) - (size_t)pos,
			"%s\n", default_plugins[i]);
	}

	write_text_file(UR0_DIR "/tai.txt", cfg);
}

static int rewrite_taihen_config_paths(uint8_t *seg, uint32_t seg_sz)
{
	static const char *const old_cfgs[] = {
		"ux0:tai/config.txt",
		"ur0:tai/config.txt",
		"vs0:tai/config.txt",
		"sd0:tai/config.txt",
		"imc0:tai/config.txt",
		"uma0:tai/config.txt",
		"xmc0:tai/config.txt",
		"ux0:/tai/config.txt",
		"ur0:/tai/config.txt",
	};
	static const char new_cfg[] = "ur0:gameos/tai.txt";
	const size_t new_len = sizeof(new_cfg);
	int hits = 0;

	for (size_t k = 0; k < sizeof(old_cfgs) / sizeof(old_cfgs[0]); k++) {
		size_t olen = sce_paf_strlen(old_cfgs[k]) + 1u;
		if (olen < new_len || seg_sz < olen)
			continue;

		for (uint32_t i = 0; i <= seg_sz - (uint32_t)olen; i++) {
			if (sce_paf_memcmp(seg + i, old_cfgs[k], olen) != 0)
				continue;

			sce_paf_memcpy(seg + i, new_cfg, new_len);
			if (olen > new_len)
				sce_paf_memset(seg + i + new_len, 0, olen - new_len);
			hits++;
		}
	}

	return hits;
}

static int patch_taihen_image(
	const char *taihen_src,
	uint8_t *buf,
	uint32_t orig_sz,
	int *patched_out)
{
	SceUID fd = sceIoOpen(taihen_src, SCE_O_RDONLY, 0);
	if (fd < 0)
		return fd;

	int r = sceIoRead(fd, buf, orig_sz);
	sceIoClose(fd);
	if (r != (int)orig_sz)
		return TAIHEN_ERR_SHORT_READ;

	if (sce_paf_memcmp(buf, "SCE\0", 4) != 0 || (buf[8] & SELF_ATTR_FSELF) == 0)
		return TAIHEN_ERR_NOT_FSELF;

	uint64_t elf_off  = rd64(buf + SELF_OFF_ELF);
	uint64_t phdr_off = rd64(buf + SELF_OFF_PHDR);
	uint64_t sec_off  = rd64(buf + SELF_OFF_SEC);
	if (elf_off + ELF_OFF_PHNUM + 2u > orig_sz)
		return TAIHEN_ERR_BAD_HEADER;

	uint16_t phnum = rd16(buf + (uint32_t)elf_off + ELF_OFF_PHNUM);
	if (phnum == 0u)
		phnum = 1u;
	if (phnum > ELF_MAX_SEGS)
		phnum = ELF_MAX_SEGS;

	if (phdr_off + (uint64_t)phnum * PHDR_ENTRY_SIZE > orig_sz ||
	    sec_off  + (uint64_t)phnum * SEC_ENTRY_SIZE  > orig_sz)
		return TAIHEN_ERR_BAD_HEADER;

	uint8_t *patched_segs[ELF_MAX_SEGS];
	uint32_t patched_lens[ELF_MAX_SEGS];
	uint32_t patched_offs[ELF_MAX_SEGS];
	sce_paf_memset(patched_segs, 0, sizeof(patched_segs));
	sce_paf_memset(patched_lens, 0, sizeof(patched_lens));
	sce_paf_memset(patched_offs, 0, sizeof(patched_offs));

	int      total_hits = 0;
	int      ret        = TAIHEN_OK;
	uint32_t cur_total  = orig_sz;
	SceUID   out        = -1;
	int      ok         = 0;
	uint32_t written    = 0;
	uint8_t  pad[16];
	sce_paf_memset(pad, 0, sizeof(pad));

	for (uint16_t idx = 0; idx < phnum; idx++) {
		uint32_t po = (uint32_t)phdr_off + (uint32_t)idx * PHDR_ENTRY_SIZE;
		uint32_t so = (uint32_t)sec_off  + (uint32_t)idx * SEC_ENTRY_SIZE;

		uint32_t p_type   = rd32(buf + po + PHDR_OFF_TYPE);
		uint32_t p_filesz = rd32(buf + po + PHDR_OFF_FILESZ);
		uint64_t s_off    = rd64(buf + so + SEC_OFF_OFFSET);
		uint64_t s_sz     = rd64(buf + so + SEC_OFF_SIZE);
		uint64_t s_comp   = rd64(buf + so + SEC_OFF_COMP);

		if (p_type != PT_LOAD || p_filesz == 0u)
			continue;
		if (p_filesz > TAIHEN_MAX_SEG0_SIZE || s_off + s_sz > orig_sz) {
			if (idx == 0u) {
				ret = TAIHEN_ERR_BAD_SEG;
				goto cleanup;
			}
			continue;
		}

		uint8_t *seg = (uint8_t *)sce_paf_malloc(p_filesz);
		if (!seg) {
			ret = TAIHEN_ERR_SEG_ALLOC;
			goto cleanup;
		}

		if (s_comp == SELF_COMP_ZLIB) {
			int32_t inflated = paf::compress::Decompress(
				seg, (size_t)p_filesz,
				buf + (uint32_t)s_off, (size_t)s_sz,
				paf::compress::DecompressType_Zlib);
			if (inflated != (int32_t)p_filesz) {
				sce_paf_free(seg);
				if (idx == 0u) {
					ret = TAIHEN_ERR_DECOMPRESS;
					goto cleanup;
				}
				continue;
			}
		} else if (s_comp == SELF_COMP_NONE && s_sz == p_filesz) {
			sce_paf_memcpy(seg, buf + (uint32_t)s_off, p_filesz);
		} else {
			sce_paf_free(seg);
			if (idx == 0u) {
				ret = TAIHEN_ERR_BAD_COMP;
				goto cleanup;
			}
			continue;
		}

		int hits = rewrite_taihen_config_paths(seg, p_filesz);
		if (hits > 0) {
			uint32_t new_off = (cur_total + TAIHEN_ALIGN_MASK) & ~TAIHEN_ALIGN_MASK;
			patched_segs[idx] = seg;
			patched_lens[idx] = p_filesz;
			patched_offs[idx] = new_off;
			cur_total         = new_off + p_filesz;
			total_hits       += hits;

			wr64(buf + so + SEC_OFF_OFFSET, (uint64_t)new_off);
			wr64(buf + so + SEC_OFF_SIZE,   (uint64_t)p_filesz);
			wr64(buf + so + SEC_OFF_COMP,   (uint64_t)SELF_COMP_NONE);
		} else {
			sce_paf_free(seg);
		}
	}

	if (total_hits < 1) {
		ret = TAIHEN_ERR_NO_PATTERN;
		goto cleanup;
	}

	wr64(buf + SELF_OFF_FILE_SIZE, (uint64_t)cur_total);

	out = sceIoOpen(
		UR0_DIR "/taihen.skprx", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
	if (out < 0) {
		ret = out;
		goto cleanup;
	}

	ok      = (sceIoWrite(out, buf, orig_sz) == (int)orig_sz);
	written = orig_sz;

	for (uint16_t idx = 0; ok && idx < phnum; idx++) {
		if (!patched_segs[idx])
			continue;
		uint32_t pad_len = patched_offs[idx] - written;
		if (pad_len > 0u) {
			ok = (sceIoWrite(out, pad, pad_len) == (int)pad_len);
			written += pad_len;
		}
		if (ok) {
			ok = (sceIoWrite(out, patched_segs[idx], patched_lens[idx]) == (int)patched_lens[idx]);
			written += patched_lens[idx];
		}
	}

	sceIoClose(out);

	if (!ok) {
		sceIoRemove(UR0_DIR "/taihen.skprx");
		ret = TAIHEN_ERR_WRITE;
		goto cleanup;
	}

	*patched_out = total_hits;
	ensure_gameos_tai_config();

cleanup:
	for (uint16_t idx = 0; idx < ELF_MAX_SEGS; idx++) {
		if (patched_segs[idx])
			sce_paf_free(patched_segs[idx]);
	}
	return ret;
}

/* clone taihen.skprx (ur0 -> ux0 -> vs0 -> os0) and rewrite all config.txt paths */
static int prepare_gameos_taihen(int *patched_out)
{
	static const char *const candidates[] = {
		"ur0:tai/taihen.skprx",
		"ux0:tai/taihen.skprx",
		"vs0:tai/taihen.skprx",
		"os0:tai/taihen.skprx",
	};

	*patched_out = 0;

	const char *taihen_src = NULL;
	SceIoStat   st;
	for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
		if (sceIoGetstat(candidates[i], &st) >= 0) {
			taihen_src = candidates[i];
			break;
		}
	}
	if (!taihen_src) {
		sceIoRemove(UR0_DIR "/taihen.skprx");
		return TAIHEN_ERR_STAT;
	}
	if (st.st_size < TAIHEN_MIN_SIZE || st.st_size > TAIHEN_MAX_SIZE) {
		sceIoRemove(UR0_DIR "/taihen.skprx");
		return TAIHEN_ERR_BAD_SIZE;
	}

	uint32_t orig_sz = (uint32_t)st.st_size;
	uint8_t *buf     = (uint8_t *)sce_paf_malloc(orig_sz);
	if (!buf)
		return TAIHEN_ERR_NO_MEM;

	int ret = patch_taihen_image(taihen_src, buf, orig_sz, patched_out);
	sce_paf_free(buf);
	if (ret < 0)
		sceIoRemove(UR0_DIR "/taihen.skprx");
	return ret;
}

static int installed_fw_matches_detected(const GameosFwInfo *fw)
{
	if (!fw || !fw->supported)
		return 0;

	char installed[16];
	int len = read_small_text(GAMEOS_FW_TARGET_PATH, installed, sizeof(installed));
	if (len < 4) {
		/* legacy installs prior to dual-FW support only shipped 3.65 */
		return (fw->raw_fw & FW_MAJOR_MINOR_MASK) == FW_365_MM;
	}

	return sce_paf_memcmp(installed, fw->fw_tag, 4) == 0;
}

int gameos_is_profile_installed(GameosProfile profile)
{
	if ((unsigned)profile >= (unsigned)GAMEOS_PROFILE_COUNT)
		return 0;

	GameosFwInfo fw;
	gameos_detect_real_fw(&fw);
	if (!installed_fw_matches_detected(&fw))
		return 0;

	const ProfileSpec &spec = s_profile_specs[profile];
	SceIoStat st;

	if (fw.is_tool) {
		static const char *const common_tool[] = {
			GAMEOS_NSBL_TOOL_PATH,
			UR0_DIR "/psp2cfg_t.txt",
			UR0_DIR "/gameos.skprx",
			UR0_DIR "/gameos_stubs_t.skprx",
			UR0_DIR "/appmgr.skprx",
			UR0_DIR "/kd/av_config.skprx",
			UR0_DIR "/kd/coredump.skprx",
			UR0_DIR "/kd/power.skprx",
			UR0_DIR "/kd/sysmodule_net.skprx",
			UR0_DIR "/us/libnetctl.suprx",
			UR0_DIR "/us/libshellsvc.suprx",
			UR0_LOADER_PATH,
		};

		if (sceIoGetstat(s_tool_bundle_paths[profile], &st) < 0)
			return 0;

		for (size_t i = 0; i < sizeof(common_tool) / sizeof(common_tool[0]); i++) {
			if (sceIoGetstat(common_tool[i], &st) < 0)
				return 0;
		}

		const char *net_mod = ((fw.raw_fw & FW_MAJOR_MINOR_MASK) == FW_365_MM)
			? UR0_DIR "/kd/net_ps_dev.skprx"
			: UR0_DIR "/kd/net_ps.skprx";

		return (sceIoGetstat(net_mod, &st) >= 0) ? 1 : 0;
	}

	static const char *const common[] = {
		UR0_DIR "/gameos.skprx",
		UR0_DIR "/gameos_stubs.skprx",
		UR0_DIR "/appmgr.skprx",
		UR0_DIR "/kd/av_config.skprx",
		UR0_DIR "/kd/power.skprx",
		UR0_DIR "/kd/sysmodule_net.skprx",
		UR0_DIR "/us/libnetctl.suprx",
		UR0_DIR "/us/libshellsvc.suprx",
		UR0_LOADER_PATH,
	};

	if (sceIoGetstat(spec.nsbl_path,   &st) < 0 ||
	    sceIoGetstat(spec.bundle_path, &st) < 0 ||
	    sceIoGetstat(spec.config_path, &st) < 0)
		return 0;

	for (size_t i = 0; i < sizeof(common) / sizeof(common[0]); i++) {
		if (sceIoGetstat(common[i], &st) < 0)
			return 0;
	}

	const char *net_mod = spec.needs_network
		? UR0_DIR "/kd/net_ps.skprx"
		: UR0_DIR "/kd/net_ps_stub.skprx";

	if (sceIoGetstat(net_mod, &st) < 0)
		return 0;

	return 1;
}

int gameos_is_installed(void)
{
	return gameos_is_profile_installed(GAMEOS_PROFILE_DEFAULT);
}

static int install_payload_files(
	const GameosFwInfo *fw,
	uint8_t *copy_buf,
	GameosInstallResult *res)
{
	if (fw->is_tool) {
		for (int i = 0; i < NUM_TOOL_FW_PAYLOADS; i++) {
			char src[128], dst[128];
			sce_paf_snprintf(
				src, sizeof(src), "app0:data/%s/%s",
				fw->data_subdir, s_tool_fw_payload_files[i]);
			sce_paf_snprintf(
				dst, sizeof(dst), "%s/%s",
				UR0_DIR, s_tool_fw_payload_files[i]);

			int r = copy_file(src, dst, copy_buf, COPY_BUF_SZ);
			if (r < 0) {
				sce_paf_snprintf(
					res->error_msg, sizeof(res->error_msg),
					"Failed to install %s/%s (0x%08X).",
					fw->data_subdir, s_tool_fw_payload_files[i], r);
				return r;
			}
			res->copied_count++;
		}

		const char *net_rel = ((fw->raw_fw & FW_MAJOR_MINOR_MASK) == FW_365_MM)
			? "kd/net_ps_dev.skprx"
			: "kd/net_ps.skprx";
		char nsrc[128], ndst[128];
		sce_paf_snprintf(nsrc, sizeof(nsrc), "app0:data/%s/%s", fw->data_subdir, net_rel);
		sce_paf_snprintf(ndst, sizeof(ndst), "%s/%s", UR0_DIR, net_rel);

		int nr = copy_file(nsrc, ndst, copy_buf, COPY_BUF_SZ);
		if (nr < 0) {
			sce_paf_snprintf(
				res->error_msg, sizeof(res->error_msg),
				"Failed to install %s/%s (0x%08X).", fw->data_subdir, net_rel, nr);
			return nr;
		}
		res->copied_count++;
	} else {
		for (int i = 0; i < NUM_FW_PAYLOADS; i++) {
			char src[128], dst[128];
			sce_paf_snprintf(src, sizeof(src), "app0:data/%s/%s", fw->data_subdir, s_fw_payload_files[i]);
			sce_paf_snprintf(dst, sizeof(dst), "%s/%s", UR0_DIR, s_fw_payload_files[i]);

			int r = copy_file(src, dst, copy_buf, COPY_BUF_SZ);
			if (r < 0) {
				sce_paf_snprintf(
					res->error_msg, sizeof(res->error_msg),
					"Failed to install %s/%s (0x%08X).", fw->data_subdir, s_fw_payload_files[i], r);
				return r;
			}
			res->copied_count++;
		}

		for (int i = 0; i < NUM_SHARED_PAYLOADS; i++) {
			char src[128], dst[128];
			sce_paf_snprintf(src, sizeof(src), "app0:data/%s", s_shared_payload_files[i]);
			sce_paf_snprintf(dst, sizeof(dst), "%s/%s", UR0_DIR, s_shared_payload_files[i]);

			int r = copy_file(src, dst, copy_buf, COPY_BUF_SZ);
			if (r < 0) {
				sce_paf_snprintf(
					res->error_msg, sizeof(res->error_msg),
					"Failed to install %s (0x%08X).", s_shared_payload_files[i], r);
				return r;
			}
			res->copied_count++;
		}
	}

	int lr = copy_file(APP_LOADER_PATH, UR0_LOADER_PATH, copy_buf, COPY_BUF_SZ);
	if (lr < 0) {
		sce_paf_snprintf(
			res->error_msg, sizeof(res->error_msg),
			"Failed to install kernel plugin (0x%08X).", lr);
		return lr;
	}
	res->loader_copied = 1;

	return SYNC_OK;
}

int gameos_install(GameosInstallResult *out)
{
	GameosInstallResult res;
	sce_paf_memset(&res, 0, sizeof(res));

	GameosFwInfo fw;
	gameos_detect_real_fw(&fw);
	res.total_count = fw.is_tool ? (NUM_TOOL_FW_PAYLOADS + 1) : NUM_PAYLOADS;
	if (fw.is_tool && fw.supported)
		sce_paf_snprintf(res.fw_tag, sizeof(res.fw_tag), "%s-TOOL", fw.fw_tag);
	else
		sce_paf_snprintf(res.fw_tag, sizeof(res.fw_tag), "%s", fw.fw_tag);

	if (!fw.supported) {
		sce_paf_snprintf(
			res.error_msg, sizeof(res.error_msg),
			"Unsupported real firmware (%s).\n\nGameOS supports 3.60 and 3.65 CEX/TOOL.",
			fw.fw_tag);
		if (out)
			*out = res;
		return SYNC_ERR_UNSUPPORTED_FW;
	}

	sceIoMkdir(UR0_DIR, 0777);
	sceIoMkdir(UR0_DIR "/kd", 0777);
	sceIoMkdir(UR0_DIR "/us", 0777);
	sceIoMkdir(UR0_TAI_DIR, 0777);

	uint8_t *copy_buf = (uint8_t *)sce_paf_malloc(COPY_BUF_SZ);
	if (!copy_buf) {
		sce_paf_snprintf(res.error_msg, sizeof(res.error_msg), "Insufficient memory.");
		if (out)
			*out = res;
		return SYNC_ERR_NO_MEM;
	}

	int ret = install_payload_files(&fw, copy_buf, &res);
	sce_paf_free(copy_buf);
	if (ret < 0) {
		if (out)
			*out = res;
		return ret;
	}

	res.taihen_ret = prepare_gameos_taihen(&res.taihen_hits);

	char fw_line[16];
	sce_paf_snprintf(fw_line, sizeof(fw_line), "%s\n", fw.fw_tag);
	write_text_file(GAMEOS_FW_TARGET_PATH, fw_line);

	char app_stamp[128];
	if (read_small_text("app0:data/sync_stamp.txt", app_stamp, sizeof(app_stamp)) > 0)
		write_text_file(UR0_DIR "/.sync_stamp", app_stamp);

	res.ok = 1;
	if (out)
		*out = res;
	return SYNC_OK;
}

int gameos_inspect_taihen_config(GameosTaihenConfigState *out)
{
	if (!out)
		return GAMEOS_TAIHEN_ERR_ARG;

	char *scratch = (char *)sce_paf_malloc(GAMEOS_TAIHEN_CFG_MAX_BYTES);
	if (!scratch)
		return SYNC_ERR_NO_MEM;

	int ret = gameos_taihen_inspect_active(out, scratch, GAMEOS_TAIHEN_CFG_MAX_BYTES);
	sce_paf_free(scratch);
	return ret;
}

int gameos_configure_taihen_config(
	GameosTaihenConfigState *out_state,
	char *out_bak_path,
	size_t out_bak_sz,
	int *out_already,
	char *err_buf,
	size_t err_sz)
{
	if (err_buf && err_sz > 0)
		err_buf[0] = '\0';

	GameosTaihenConfigState local_state;
	GameosTaihenConfigState *st = out_state ? out_state : &local_state;

	char *src_buf = (char *)sce_paf_malloc(GAMEOS_TAIHEN_CFG_MAX_BYTES);
	char *dst_buf = (char *)sce_paf_malloc(GAMEOS_TAIHEN_CFG_MAX_BYTES + 128u);
	if (!src_buf || !dst_buf) {
		if (src_buf)
			sce_paf_free(src_buf);
		if (dst_buf)
			sce_paf_free(dst_buf);
		if (err_buf && err_sz > 0)
			sce_paf_snprintf(err_buf, err_sz, "Insufficient memory to edit taiHEN config.");
		return SYNC_ERR_NO_MEM;
	}

	int ret = gameos_taihen_apply_loader_edit(
		src_buf, GAMEOS_TAIHEN_CFG_MAX_BYTES,
		dst_buf, GAMEOS_TAIHEN_CFG_MAX_BYTES + 128u,
		st, out_bak_path, out_bak_sz, out_already);

	sce_paf_free(dst_buf);
	sce_paf_free(src_buf);

	if (ret != GAMEOS_TAIHEN_OK && err_buf && err_sz > 0) {
		const char *cfg_p = st->config_path[0] ? st->config_path : GAMEOS_TAIHEN_UR0_CFG;
		if (ret == GAMEOS_TAIHEN_ERR_BACKUP) {
			sce_paf_snprintf(
				err_buf, err_sz,
				"Failed to back up %s.\n\nNo changes were made. Please edit it manually.",
				cfg_p);
		} else if (ret == GAMEOS_TAIHEN_ERR_TOO_LARGE) {
			sce_paf_snprintf(
				err_buf, err_sz,
				"%s is too large to edit automatically.\n\nPlease add %s under *KERNEL manually.",
				cfg_p, GAMEOS_TAIHEN_LOADER_ENTRY);
		} else {
			sce_paf_snprintf(
				err_buf, err_sz,
				"Failed to update %s (err %d).\n\nPlease add %s under *KERNEL manually.",
				cfg_p, ret, GAMEOS_TAIHEN_LOADER_ENTRY);
		}
	}

	return ret;
}

static void remove_dir_recursive(const char *path)
{
	SceUID dir = sceIoDopen(path);
	if (dir < 0)
		return;

	SceIoDirent ent;
	for (;;) {
		sce_paf_memset(&ent, 0, sizeof(ent));
		if (sceIoDread(dir, &ent) <= 0)
			break;

		int is_dot = ent.d_name[0] == '.' &&
		             (ent.d_name[1] == '\0' || (ent.d_name[1] == '.' && ent.d_name[2] == '\0'));
		if (is_dot)
			continue;

		char child[256];
		sce_paf_snprintf(child, sizeof(child), "%s/%s", path, ent.d_name);

		if (SCE_S_ISDIR(ent.d_stat.st_mode))
			remove_dir_recursive(child);
		else
			sceIoRemove(child);
	}

	sceIoDclose(dir);
	sceIoRmdir(path);
}

int gameos_delete(char *err_buf, size_t err_sz)
{
	remove_dir_recursive(UR0_DIR);

	SceIoStat st;
	if (sceIoGetstat(UR0_LOADER_PATH, &st) >= 0) {
		int r = sceIoRemove(UR0_LOADER_PATH);
		if (r < 0) {
			if (err_buf && err_sz > 0)
				sce_paf_snprintf(err_buf, err_sz, "Failed to delete kernel plugin (0x%08X).", r);
			return r;
		}
	}

	if (sceIoGetstat(UR0_DIR "/gameos.skprx", &st) >= 0) {
		if (err_buf && err_sz > 0)
			sce_paf_snprintf(err_buf, err_sz, "Failed to delete GameOS files.");
		return SYNC_ERR_DELETE_FAILED;
	}

	return SYNC_OK;
}

int gameos_prepare_boot(const char *self_path, GameosProfile profile, char *err_buf, size_t err_sz)
{
	if ((unsigned)profile >= (unsigned)GAMEOS_PROFILE_COUNT) {
		sce_paf_snprintf(err_buf, err_sz, "Invalid GameOS profile selected.");
		return SYNC_ERR_BAD_PROFILE;
	}

	GameosFwInfo fw;
	gameos_detect_real_fw(&fw);
	if (!fw.supported) {
		sce_paf_snprintf(
			err_buf, err_sz,
			"Unsupported real firmware (%s).\n\nGameOS supports 3.60 and 3.65 CEX/TOOL.",
			fw.fw_tag);
		return SYNC_ERR_UNSUPPORTED_FW;
	}

	if (!installed_fw_matches_detected(&fw)) {
		sce_paf_snprintf(
			err_buf, err_sz,
			"Installed GameOS files do not match real firmware (%s).\n\n"
			"Reinstall GameOS from [Manage GameOS] first.",
			fw.fw_tag);
		return SYNC_ERR_FW_MISMATCH;
	}

	if (!gameos_is_profile_installed(profile)) {
		sce_paf_snprintf(
			err_buf, err_sz,
			"GameOS files for this profile are missing.\n\nReinstall GameOS from [Manage GameOS] first.");
		return SYNC_ERR_NOT_INSTALLED;
	}

	if (!is_loader_stub_linked()) {
		GameosTaihenConfigState tcfg;
		const char *cfg_path = GAMEOS_TAIHEN_UR0_CFG;
		if (gameos_inspect_taihen_config(&tcfg) == GAMEOS_TAIHEN_OK && tcfg.config_path[0])
			cfg_path = tcfg.config_path;

		sce_paf_snprintf(
			err_buf, err_sz,
			"The GameOS kernel plugin is not active.\n\n"
			"Add %s under *KERNEL in %s and restart your system.",
			GAMEOS_TAIHEN_LOADER_ENTRY, cfg_path);
		return SYNC_ERR_LOADER_INACTIVE;
	}

	if (fw.is_tool) {
		uint32_t loader_ver = 0;
		if (gameosLoaderGetStatus(&loader_ver) != GAMEOS_OK || loader_ver < 0x00010600u) {
			sce_paf_snprintf(
				err_buf, err_sz,
				"The active gameos_loader.skprx must be updated for Development Kit support.\n\n"
				"Reinstall GameOS from [Manage GameOS] and restart your system.");
			return SYNC_ERR_LOADER_INACTIVE;
		}
	}

	int is_host0_wait = (sce_paf_strcmp(self_path, GAMEOS_BOOT_CFG_HOST0_WAIT) == 0);
	if (is_host0_wait) {
		if (!fw.is_tool) {
			sce_paf_snprintf(err_buf, err_sz, "host0: launch is only available on Development Kit units.");
			return SYNC_ERR_UNSUPPORTED_FW;
		}
	} else {
		SceIoStat st;
		if (sceIoGetstat(self_path, &st) < 0) {
			sce_paf_snprintf(err_buf, err_sz, "The selected application could not be found.");
			return SYNC_ERR_TARGET_MISSING;
		}
	}

	char cfg_line[256];
	sce_paf_snprintf(cfg_line, sizeof(cfg_line), "%s\n", self_path);

	int r = write_text_file(UR0_DIR "/boot.cfg", cfg_line);
	if (r < 0) {
		sce_paf_snprintf(err_buf, err_sz, "Failed to write boot target (0x%08X).", r);
		return r;
	}

	return SYNC_OK;
}

int gameos_execute_boot(GameosProfile profile)
{
	if ((unsigned)profile >= (unsigned)GAMEOS_PROFILE_COUNT)
		profile = GAMEOS_PROFILE_DEFAULT;

	const ProfileSpec &spec = s_profile_specs[profile];

	GameosBootRequest req;
	sce_paf_memset(&req, 0, sizeof(req));
	req.size = sizeof(req);
	req.mode = GAMEOS_BOOT_MODE_DEFAULT;

	if (gameos_is_tool()) {
		sce_paf_snprintf(req.nsbl_path,   sizeof(req.nsbl_path),   "%s", GAMEOS_NSBL_TOOL_PATH);
		sce_paf_snprintf(req.bundle_path, sizeof(req.bundle_path), "%s", s_tool_bundle_paths[profile]);
	} else {
		sce_paf_snprintf(req.nsbl_path,   sizeof(req.nsbl_path),   "%s", spec.nsbl_path);
		sce_paf_snprintf(req.bundle_path, sizeof(req.bundle_path), "%s", spec.bundle_path);
	}

	return gameosLoaderBoot(&req);
}
