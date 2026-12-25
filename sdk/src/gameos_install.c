/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * GameOS SDK opt-in installer and taiHEN config management.
 *
 * Copyright (C) 2026 shoui520
 *
 * Mirrors the GameOS PAF Manager's "Install" workflow without requiring the
 * standalone GameOS Manager VPK. Requires the calling executable to be built
 * UNSAFE so stock-OS userspace I/O can write to ur0:gameos/, ur0:tai/, and
 * the active taiHEN config.txt (ux0:tai/config.txt or ur0:tai/config.txt).
 */

#include "../include/gameos_sdk.h"
#include "gameos_internal.h"
#include "gameos_inflate.h"
#include "../../include/gameos_taihen_cfg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/power.h>

#define ARRAY_LEN(arr)				(sizeof(arr) / sizeof((arr)[0]))

#define UR0_DIR						"ur0:gameos"
#define UR0_TAI_DIR					"ur0:tai"
#define UR0_LOADER_PATH				"ur0:tai/gameos_loader.skprx"
#define FW_TARGET_PATH				"ur0:gameos/fw_target.txt"
#define DEFAULT_PAYLOAD_DIR_PRIMARY	"app0:gameos_data"
#define DEFAULT_PAYLOAD_DIR_ALT		"app0:data"

#define SCE_ERRNO_EACCES			((int)0x8001000Du)
#define COPY_BUF_SZ					(64u * 1024u)

/* Unspoofable SceLibKernel SceModuleInfo fingerprints & flash SELF layout */
#define FW_MAJOR_MINOR_MASK			0xFFFF0000u
#define FW_360_MM					0x03600000u
#define FW_365_MM					0x03650000u
#define FW_368_MM					0x03680000u
#define FW_374_MM					0x03740000u
#define FW_360_FULL					0x03600011u
#define FW_365_FULL					0x03650011u
#define LIBKERNEL_FP_360_CEX		0xF9C9C52Fu
#define LIBKERNEL_FP_365_CEX		0x016A1B6Fu
#define LIBKERNEL_FP_368_CEX		0x89253458u
#define LIBKERNEL_FP_374_CEX		0xC1D3CF03u
#define MODINFO_SIZE_MIN			0x5Cu
#define MODINFO_VER_101				0x0101u
#define MODINFO_OFF_NAME			0x04u
#define MODINFO_OFF_LIBENT_TOP		0x24u
#define MODINFO_OFF_LIBENT_BTM		0x28u
#define MODINFO_OFF_LIBSTUB_TOP		0x2Cu
#define MODINFO_OFF_LIBSTUB_BTM		0x30u
#define MODINFO_OFF_FINGERPRINT		0x34u
#define SELF_OFF_APPINFO			0x38u
#define SELF_APPINFO_OFF_VER		0x10u
#define SELF_APPINFO_VER_SHIFT		16u
#define SELF_HDR_PROBE_SZ			256u
#define FW_VERSION_MIN				0x01000000u
#define FW_VERSION_MAX				0x09990000u
#define MODULE_LIST_MAX				64u

/* FSELF header offsets for cloning & patching taihen.skprx */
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
	TAIHEN_PATCH_OK             =  0,
	TAIHEN_PATCH_ERR_STAT       = -1,
	TAIHEN_PATCH_ERR_BAD_SIZE   = -2,
	TAIHEN_PATCH_ERR_NO_MEM     = -3,
	TAIHEN_PATCH_ERR_SHORT_READ = -4,
	TAIHEN_PATCH_ERR_NOT_FSELF  = -5,
	TAIHEN_PATCH_ERR_BAD_HEADER = -6,
	TAIHEN_PATCH_ERR_BAD_SEG    = -7,
	TAIHEN_PATCH_ERR_SEG_ALLOC  = -8,
	TAIHEN_PATCH_ERR_DECOMPRESS = -9,
	TAIHEN_PATCH_ERR_BAD_COMP   = -10,
	TAIHEN_PATCH_ERR_NO_PATTERN = -11,
	TAIHEN_PATCH_ERR_WRITE      = -12,
};

typedef struct SdkFwInfo {
	uint32_t raw_fw;
	int      supported;
	int      is_tool;
	char     fw_tag[16];
	char     data_subdir[16];
} SdkFwInfo;

/* Firmware-specific CEX payloads from <payload_dir>/fw360/ or fw365/ */
static const char *const s_cex_fw_payloads[] = {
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

/* Firmware-independent CEX payloads from <payload_dir>/ */
static const char *const s_cex_shared_payloads[] = {
	"psp2config.txt",
	"psp2cfg_n.txt",
	"kd/net_ps_stub.skprx",
};

/* Firmware-specific TOOL payloads from <payload_dir>/fw360/ or fw365/ */
static const char *const s_tool_fw_payloads[] = {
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

/* ============================================================================
 * Little-endian & file helpers
 * ============================================================================ */

static uint16_t rd16_le(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32_le(const uint8_t *p)
{
	return (uint32_t)p[0]        | ((uint32_t)p[1] << 8) |
	      ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd64_le(const uint8_t *p)
{
	return (uint64_t)rd32_le(p) | ((uint64_t)rd32_le(p + 4) << 32);
}

static void wr64_le(uint8_t *p, uint64_t v)
{
	for (int i = 0; i < 8; i++)
		p[i] = (uint8_t)((v >> (i * 8)) & 0xFFu);
}

static int file_exists_nonempty(const char *path)
{
	SceIoStat st;
	if (sceIoGetstat(path, &st) < 0)
		return 0;

	return (!SCE_S_ISDIR(st.st_mode) && st.st_size > 0) ? 1 : 0;
}

static int copy_file(const char *src, const char *dst, uint8_t *buf, size_t buf_sz)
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
		int r = sceIoRead(in, buf, buf_sz);
		if (r < 0) {
			total = r;
			break;
		}
		if (r == 0)
			break;

		int w = sceIoWrite(out, buf, (SceSize)r);
		if (w != r) {
			total = (w < 0) ? w : GAMEOS_SDK_ERR_INSTALL_IO;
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

	int n = sceIoRead(fd, buf, buf_sz - 1u);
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

	size_t len = strlen(text);
	int    w   = sceIoWrite(fd, text, len);
	sceIoClose(fd);

	if (w == (int)len)
		return 0;

	return (w < 0) ? w : GAMEOS_SDK_ERR_INSTALL_IO;
}

/* ============================================================================
 * 3-Layer Unspoofable Firmware & Unit Detection
 * ============================================================================ */

static uint32_t detect_fw_from_libkernel_fp(void)
{
	SceUID  uids[MODULE_LIST_MAX];
	SceSize count = MODULE_LIST_MAX;

	if (sceKernelGetModuleList(0xFF, uids, &count) < 0)
		return 0u;

	static const char target_name[] = "SceLibKernel";

	for (SceSize i = 0; i < count; i++) {
		SceKernelModuleInfo info;
		memset(&info, 0, sizeof(info));
		info.size = sizeof(info);

		if (sceKernelGetModuleInfo(uids[i], &info) < 0)
			continue;
		if (strcmp(info.module_name, target_name) != 0)
			continue;

		const uint8_t *seg0  = (const uint8_t *)info.segments[0].vaddr;
		uint32_t       memsz = info.segments[0].memsz;
		if (!seg0 || memsz < MODINFO_SIZE_MIN)
			return 0u;

		for (uint32_t off = 0; off + MODINFO_SIZE_MIN <= memsz; off += 4u) {
			if (rd16_le(seg0 + off) != 0u || rd16_le(seg0 + off + 2u) != MODINFO_VER_101)
				continue;
			if (memcmp(seg0 + off + MODINFO_OFF_NAME, target_name, sizeof(target_name)) != 0)
				continue;

			uint32_t ent_top  = rd32_le(seg0 + off + MODINFO_OFF_LIBENT_TOP);
			uint32_t ent_btm  = rd32_le(seg0 + off + MODINFO_OFF_LIBENT_BTM);
			uint32_t stub_top = rd32_le(seg0 + off + MODINFO_OFF_LIBSTUB_TOP);
			uint32_t stub_btm = rd32_le(seg0 + off + MODINFO_OFF_LIBSTUB_BTM);
			if (!(ent_top < ent_btm && ent_btm <= memsz &&
			      stub_top <= stub_btm && stub_btm <= memsz))
				continue;

			uint32_t fp = rd32_le(seg0 + off + MODINFO_OFF_FINGERPRINT);
			if (fp == LIBKERNEL_FP_360_CEX)
				return FW_360_FULL;
			if (fp == LIBKERNEL_FP_365_CEX)
				return FW_365_FULL;
			if (fp == LIBKERNEL_FP_368_CEX)
				return FW_368_MM;
			if (fp == LIBKERNEL_FP_374_CEX)
				return FW_374_MM;
			return 0u;
		}
		break;
	}

	return 0u;
}

static uint32_t detect_fw_from_flash_self(void)
{
	static const char *const probes[] = {
		"vs0:sys/external/libshellsvc.suprx",
		"os0:us/libkernel.suprx",
		"os0:kd/sysmem.skprx",
	};

	uint8_t hdr[SELF_HDR_PROBE_SZ];

	for (size_t i = 0; i < ARRAY_LEN(probes); i++) {
		SceUID fd = sceIoOpen(probes[i], SCE_O_RDONLY, 0);
		if (fd < 0)
			continue;

		int n = sceIoRead(fd, hdr, sizeof(hdr));
		sceIoClose(fd);
		if (n < 0x60 || memcmp(hdr, "SCE\0", 4) != 0)
			continue;

		uint64_t appinfo_off = rd64_le(hdr + SELF_OFF_APPINFO);
		if (appinfo_off + 0x18u > (uint64_t)n)
			continue;

		uint64_t app_ver = rd64_le(hdr + (uint32_t)appinfo_off + SELF_APPINFO_OFF_VER);
		uint32_t fw_mm   = (uint32_t)(app_ver >> SELF_APPINFO_VER_SHIFT) & FW_MAJOR_MINOR_MASK;
		if (fw_mm >= FW_VERSION_MIN && fw_mm <= FW_VERSION_MAX)
			return fw_mm;
	}

	return 0u;
}

static int detect_is_tool_unit(void)
{
	if (gameos_sdk_is_stub_linked((uintptr_t)gameosLoaderGetUnitType)) {
		uint32_t is_tool = 0;
		if (gameosLoaderGetUnitType(&is_tool) == 0)
			return is_tool ? 1 : 0;
	}

	SceIoStat st;
	if (sceIoGetstat("os0:kd/deci4p_dfmgr.skprx", &st) >= 0)
		return 1;
	if (sceIoGetstat("vs0:sys/external/librazorhud_es4.suprx", &st) >= 0)
		return 1;

	return 0;
}

static void detect_real_fw(SdkFwInfo *out)
{
	memset(out, 0, sizeof(*out));
	out->is_tool = detect_is_tool_unit();

	uint32_t raw_fw = 0u;

	if (gameos_sdk_is_stub_linked((uintptr_t)gameosLoaderGetRealFwVersion)) {
		uint32_t kfw = 0u;
		if (gameosLoaderGetRealFwVersion(&kfw) == 0 && kfw != 0u)
			raw_fw = kfw;
	}

	if (raw_fw == 0u)
		raw_fw = detect_fw_from_libkernel_fp();

	if (raw_fw == 0u)
		raw_fw = detect_fw_from_flash_self();

	out->raw_fw = raw_fw;

	uint32_t mm = raw_fw & FW_MAJOR_MINOR_MASK;
	if (mm == 0u) {
		snprintf(out->fw_tag, sizeof(out->fw_tag), "unknown");
		return;
	}

	unsigned maj = ((raw_fw >> 28) & 0xFu) * 10u + ((raw_fw >> 24) & 0xFu);
	unsigned min = ((raw_fw >> 20) & 0xFu) * 10u + ((raw_fw >> 16) & 0xFu);
	snprintf(out->fw_tag, sizeof(out->fw_tag), "%u.%02u", maj, min);

	if (mm == FW_360_MM) {
		out->supported = 1;
		snprintf(out->data_subdir, sizeof(out->data_subdir), "fw360");
	} else if (mm == FW_365_MM) {
		out->supported = 1;
		snprintf(out->data_subdir, sizeof(out->data_subdir), "fw365");
	}
}

/* ============================================================================
 * Payload Directory Resolution
 * ============================================================================ */

static int payload_dir_looks_valid(const char *dir)
{
	if (!dir || dir[0] == '\0')
		return 0;

	char probe[256];
	snprintf(probe, sizeof(probe), "%s/gameos_loader.skprx", dir);
	if (!file_exists_nonempty(probe))
		return 0;

	snprintf(probe, sizeof(probe), "%s/fw365/gameos.skprx", dir);
	if (file_exists_nonempty(probe))
		return 1;

	snprintf(probe, sizeof(probe), "%s/fw360/gameos.skprx", dir);
	return file_exists_nonempty(probe);
}

static int resolve_payload_dir(const char *requested, char *out_dir, size_t out_sz)
{
	if (requested && requested[0] != '\0') {
		size_t len = strlen(requested);
		while (len > 0 && requested[len - 1] == '/')
			len--;
		if (len == 0 || len >= out_sz)
			return 0;
		memcpy(out_dir, requested, len);
		out_dir[len] = '\0';
		return payload_dir_looks_valid(out_dir);
	}

	static const char *const defaults[] = {
		DEFAULT_PAYLOAD_DIR_PRIMARY,
		DEFAULT_PAYLOAD_DIR_ALT,
	};

	for (size_t i = 0; i < ARRAY_LEN(defaults); i++) {
		if (payload_dir_looks_valid(defaults[i])) {
			snprintf(out_dir, out_sz, "%s", defaults[i]);
			return 1;
		}
	}

	return 0;
}

/* ============================================================================
 * Isolated taiHEN Cloning & Patching (ur0:gameos/taihen.skprx + tai.txt)
 * ============================================================================ */

static int slice_contains_ascii_ci(const char *start, const char *end, const char *needle)
{
	size_t nlen = strlen(needle);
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

		memcpy(out + out_pos, existing + ls, line_len);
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
	int  pos = snprintf(
		cfg, sizeof(cfg),
		"# PS Vita GameOS isolated taiHEN config\n"
		"*KERNEL\n");

	for (size_t i = 0; i < ARRAY_LEN(default_plugins); i++) {
		if (sceIoGetstat(default_plugins[i], &st) < 0)
			continue;
		pos += snprintf(cfg + pos, sizeof(cfg) - (size_t)pos, "%s\n", default_plugins[i]);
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

	for (size_t k = 0; k < ARRAY_LEN(old_cfgs); k++) {
		size_t olen = strlen(old_cfgs[k]) + 1u;
		if (olen < new_len || seg_sz < olen)
			continue;

		for (uint32_t i = 0; i <= seg_sz - (uint32_t)olen; i++) {
			if (memcmp(seg + i, old_cfgs[k], olen) != 0)
				continue;

			memcpy(seg + i, new_cfg, new_len);
			if (olen > new_len)
				memset(seg + i + new_len, 0, olen - new_len);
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
		return TAIHEN_PATCH_ERR_SHORT_READ;

	if (memcmp(buf, "SCE\0", 4) != 0 || (buf[8] & SELF_ATTR_FSELF) == 0)
		return TAIHEN_PATCH_ERR_NOT_FSELF;

	uint64_t elf_off  = rd64_le(buf + SELF_OFF_ELF);
	uint64_t phdr_off = rd64_le(buf + SELF_OFF_PHDR);
	uint64_t sec_off  = rd64_le(buf + SELF_OFF_SEC);
	if (elf_off + ELF_OFF_PHNUM + 2u > orig_sz)
		return TAIHEN_PATCH_ERR_BAD_HEADER;

	uint16_t phnum = rd16_le(buf + (uint32_t)elf_off + ELF_OFF_PHNUM);
	if (phnum == 0u)
		phnum = 1u;
	if (phnum > ELF_MAX_SEGS)
		phnum = ELF_MAX_SEGS;

	if (phdr_off + (uint64_t)phnum * PHDR_ENTRY_SIZE > orig_sz ||
	    sec_off  + (uint64_t)phnum * SEC_ENTRY_SIZE  > orig_sz)
		return TAIHEN_PATCH_ERR_BAD_HEADER;

	uint8_t *patched_segs[ELF_MAX_SEGS];
	uint32_t patched_lens[ELF_MAX_SEGS];
	uint32_t patched_offs[ELF_MAX_SEGS];
	memset(patched_segs, 0, sizeof(patched_segs));
	memset(patched_lens, 0, sizeof(patched_lens));
	memset(patched_offs, 0, sizeof(patched_offs));

	int      total_hits = 0;
	int      ret        = TAIHEN_PATCH_OK;
	uint32_t cur_total  = orig_sz;

	for (uint16_t idx = 0; idx < phnum; idx++) {
		uint32_t po = (uint32_t)phdr_off + (uint32_t)idx * PHDR_ENTRY_SIZE;
		uint32_t so = (uint32_t)sec_off  + (uint32_t)idx * SEC_ENTRY_SIZE;

		uint32_t p_type   = rd32_le(buf + po + PHDR_OFF_TYPE);
		uint32_t p_filesz = rd32_le(buf + po + PHDR_OFF_FILESZ);
		uint64_t s_off    = rd64_le(buf + so + SEC_OFF_OFFSET);
		uint64_t s_sz     = rd64_le(buf + so + SEC_OFF_SIZE);
		uint64_t s_comp   = rd64_le(buf + so + SEC_OFF_COMP);

		if (p_type != PT_LOAD || p_filesz == 0u)
			continue;
		if (p_filesz > TAIHEN_MAX_SEG0_SIZE || s_off + s_sz > orig_sz) {
			if (idx == 0u) {
				ret = TAIHEN_PATCH_ERR_BAD_SEG;
				goto cleanup;
			}
			continue;
		}

		uint8_t *seg = (uint8_t *)malloc(p_filesz);
		if (!seg) {
			ret = TAIHEN_PATCH_ERR_SEG_ALLOC;
			goto cleanup;
		}

		if (s_comp == SELF_COMP_ZLIB) {
			int32_t inflated = gameos_zlib_inflate(
				seg, (size_t)p_filesz,
				buf + (uint32_t)s_off, (size_t)s_sz);
			if (inflated != (int32_t)p_filesz) {
				free(seg);
				if (idx == 0u) {
					ret = TAIHEN_PATCH_ERR_DECOMPRESS;
					goto cleanup;
				}
				continue;
			}
		} else if (s_comp == SELF_COMP_NONE && s_sz == p_filesz) {
			memcpy(seg, buf + (uint32_t)s_off, p_filesz);
		} else {
			free(seg);
			if (idx == 0u) {
				ret = TAIHEN_PATCH_ERR_BAD_COMP;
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

			wr64_le(buf + so + SEC_OFF_OFFSET, (uint64_t)new_off);
			wr64_le(buf + so + SEC_OFF_SIZE,   (uint64_t)p_filesz);
			wr64_le(buf + so + SEC_OFF_COMP,   (uint64_t)SELF_COMP_NONE);
		} else {
			free(seg);
		}
	}

	if (total_hits < 1) {
		ret = TAIHEN_PATCH_ERR_NO_PATTERN;
		goto cleanup;
	}

	wr64_le(buf + SELF_OFF_FILE_SIZE, (uint64_t)cur_total);

	SceUID out = sceIoOpen(
		UR0_DIR "/taihen.skprx", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
	if (out < 0) {
		ret = out;
		goto cleanup;
	}

	uint8_t  pad[16];
	memset(pad, 0, sizeof(pad));

	int      ok      = (sceIoWrite(out, buf, orig_sz) == (int)orig_sz);
	uint32_t written = orig_sz;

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
		ret = TAIHEN_PATCH_ERR_WRITE;
		goto cleanup;
	}

	*patched_out = total_hits;
	ensure_gameos_tai_config();

cleanup:
	for (uint16_t idx = 0; idx < ELF_MAX_SEGS; idx++)
		free(patched_segs[idx]);
	return ret;
}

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
	for (size_t i = 0; i < ARRAY_LEN(candidates); i++) {
		if (sceIoGetstat(candidates[i], &st) >= 0) {
			taihen_src = candidates[i];
			break;
		}
	}
	if (!taihen_src) {
		sceIoRemove(UR0_DIR "/taihen.skprx");
		return TAIHEN_PATCH_ERR_STAT;
	}
	if (st.st_size < TAIHEN_MIN_SIZE || st.st_size > TAIHEN_MAX_SIZE) {
		sceIoRemove(UR0_DIR "/taihen.skprx");
		return TAIHEN_PATCH_ERR_BAD_SIZE;
	}

	uint32_t orig_sz = (uint32_t)st.st_size;
	uint8_t *buf     = (uint8_t *)malloc(orig_sz);
	if (!buf)
		return TAIHEN_PATCH_ERR_NO_MEM;

	int ret = patch_taihen_image(taihen_src, buf, orig_sz, patched_out);
	free(buf);
	if (ret < 0)
		sceIoRemove(UR0_DIR "/taihen.skprx");
	return ret;
}

/* ============================================================================
 * Core Payload Installation
 * ============================================================================ */

static int install_payload_files(
	const char *payload_dir,
	const SdkFwInfo *fw,
	uint8_t *copy_buf,
	GameosSdkInstallResult *res)
{
	char src[384];
	char dst[256];

	if (fw->is_tool) {
		for (size_t i = 0; i < ARRAY_LEN(s_tool_fw_payloads); i++) {
			snprintf(src, sizeof(src), "%s/%s/%s",
			         payload_dir, fw->data_subdir, s_tool_fw_payloads[i]);
			snprintf(dst, sizeof(dst), "%s/%s", UR0_DIR, s_tool_fw_payloads[i]);

			int r = copy_file(src, dst, copy_buf, COPY_BUF_SZ);
			if (r < 0) {
				snprintf(res->error_msg, sizeof(res->error_msg),
				         "Failed to install %s/%s (0x%08X).",
				         fw->data_subdir, s_tool_fw_payloads[i], (unsigned)r);
				return (r == SCE_ERRNO_EACCES)
					? GAMEOS_SDK_ERR_NO_PERMISSION
					: GAMEOS_SDK_ERR_INSTALL_IO;
			}
			res->copied_count++;
		}

		const char *net_rel = ((fw->raw_fw & FW_MAJOR_MINOR_MASK) == FW_365_MM)
			? "kd/net_ps_dev.skprx"
			: "kd/net_ps.skprx";
		snprintf(src, sizeof(src), "%s/%s/%s", payload_dir, fw->data_subdir, net_rel);
		snprintf(dst, sizeof(dst), "%s/%s", UR0_DIR, net_rel);

		int nr = copy_file(src, dst, copy_buf, COPY_BUF_SZ);
		if (nr < 0) {
			snprintf(res->error_msg, sizeof(res->error_msg),
			         "Failed to install %s/%s (0x%08X).",
			         fw->data_subdir, net_rel, (unsigned)nr);
			return (nr == SCE_ERRNO_EACCES)
				? GAMEOS_SDK_ERR_NO_PERMISSION
				: GAMEOS_SDK_ERR_INSTALL_IO;
		}
		res->copied_count++;
	} else {
		for (size_t i = 0; i < ARRAY_LEN(s_cex_fw_payloads); i++) {
			snprintf(src, sizeof(src), "%s/%s/%s",
			         payload_dir, fw->data_subdir, s_cex_fw_payloads[i]);
			snprintf(dst, sizeof(dst), "%s/%s", UR0_DIR, s_cex_fw_payloads[i]);

			int r = copy_file(src, dst, copy_buf, COPY_BUF_SZ);
			if (r < 0) {
				snprintf(res->error_msg, sizeof(res->error_msg),
				         "Failed to install %s/%s (0x%08X).",
				         fw->data_subdir, s_cex_fw_payloads[i], (unsigned)r);
				return (r == SCE_ERRNO_EACCES)
					? GAMEOS_SDK_ERR_NO_PERMISSION
					: GAMEOS_SDK_ERR_INSTALL_IO;
			}
			res->copied_count++;
		}

		for (size_t i = 0; i < ARRAY_LEN(s_cex_shared_payloads); i++) {
			snprintf(src, sizeof(src), "%s/%s", payload_dir, s_cex_shared_payloads[i]);
			snprintf(dst, sizeof(dst), "%s/%s", UR0_DIR, s_cex_shared_payloads[i]);

			int r = copy_file(src, dst, copy_buf, COPY_BUF_SZ);
			if (r < 0) {
				snprintf(res->error_msg, sizeof(res->error_msg),
				         "Failed to install %s (0x%08X).",
				         s_cex_shared_payloads[i], (unsigned)r);
				return (r == SCE_ERRNO_EACCES)
					? GAMEOS_SDK_ERR_NO_PERMISSION
					: GAMEOS_SDK_ERR_INSTALL_IO;
			}
			res->copied_count++;
		}
	}

	snprintf(src, sizeof(src), "%s/gameos_loader.skprx", payload_dir);
	int lr = copy_file(src, UR0_LOADER_PATH, copy_buf, COPY_BUF_SZ);
	if (lr < 0) {
		snprintf(res->error_msg, sizeof(res->error_msg),
		         "Failed to install kernel plugin (0x%08X).", (unsigned)lr);
		return (lr == SCE_ERRNO_EACCES)
			? GAMEOS_SDK_ERR_NO_PERMISSION
			: GAMEOS_SDK_ERR_INSTALL_IO;
	}
	res->loader_copied = 1;

	return GAMEOS_SDK_OK;
}

static void copy_taihen_state_to_info(
	const GameosTaihenConfigState *st,
	GameosSdkTaihenConfigInfo *out)
{
	if (!st || !out)
		return;

	memset(out, 0, sizeof(*out));
	out->exists             = st->exists;
	out->uses_ux0           = st->uses_ux0;
	out->has_kernel_section = st->has_kernel_section;
	out->has_loader_entry   = st->has_loader_entry;
	out->loader_file_exists = st->loader_file_exists;
	snprintf(out->config_path, sizeof(out->config_path), "%s", st->config_path);
	snprintf(out->dir_path,    sizeof(out->dir_path),    "%s", st->dir_path);
}

static int map_taihen_err(int ret)
{
	if (ret == GAMEOS_TAIHEN_OK)
		return GAMEOS_SDK_OK;
	if (ret == GAMEOS_TAIHEN_ERR_EACCES)
		return GAMEOS_SDK_ERR_NO_PERMISSION;
	return GAMEOS_SDK_ERR_TAIHEN_CONFIG;
}

/* ============================================================================
 * Public SDK Installer & taiHEN Config API
 * ============================================================================ */

int gameosSdkHasBundledPayloads(const char *payload_dir)
{
	char resolved[256];
	return resolve_payload_dir(payload_dir, resolved, sizeof(resolved));
}

int gameosSdkInspectTaihenConfig(GameosSdkTaihenConfigInfo *out)
{
	if (!out)
		return GAMEOS_SDK_ERR_INVALID_ARG;

	char *scratch = (char *)malloc(GAMEOS_TAIHEN_CFG_MAX_BYTES);
	if (!scratch)
		return GAMEOS_SDK_ERR_NO_MEM;

	GameosTaihenConfigState st;
	int ret = gameos_taihen_inspect_active(&st, scratch, GAMEOS_TAIHEN_CFG_MAX_BYTES);
	free(scratch);

	copy_taihen_state_to_info(&st, out);
	return map_taihen_err(ret);
}

int gameosSdkConfigureTaihenConfig(
	GameosSdkTaihenConfigInfo *out_info,
	char *out_bak_path,
	size_t out_bak_sz,
	int *out_already)
{
	if (out_bak_path && out_bak_sz > 0)
		out_bak_path[0] = '\0';
	if (out_already)
		*out_already = 0;

	char *src_buf = (char *)malloc(GAMEOS_TAIHEN_CFG_MAX_BYTES);
	char *dst_buf = (char *)malloc(GAMEOS_TAIHEN_CFG_MAX_BYTES + 128u);
	if (!src_buf || !dst_buf) {
		free(src_buf);
		free(dst_buf);
		return GAMEOS_SDK_ERR_NO_MEM;
	}

	GameosTaihenConfigState st;
	int ret = gameos_taihen_apply_loader_edit(
		src_buf, GAMEOS_TAIHEN_CFG_MAX_BYTES,
		dst_buf, GAMEOS_TAIHEN_CFG_MAX_BYTES + 128u,
		&st, out_bak_path, out_bak_sz, out_already);

	free(dst_buf);
	free(src_buf);

	if (out_info)
		copy_taihen_state_to_info(&st, out_info);

	return map_taihen_err(ret);
}

static void show_install_error_dialog(
	int show_dialogs,
	const GameosSdkInstallOptions *opt,
	const char *msg)
{
	if (!show_dialogs || !msg || msg[0] == '\0')
		return;

	gameos_sdk_run_msg_dialog(
		msg,
		SCE_MSG_DIALOG_BUTTON_TYPE_OK,
		opt->present_cb,
		opt->present_userdata);
}

int gameosSdkInstallEx(
	const GameosSdkInstallOptions *opt,
	GameosSdkInstallResult *out_res)
{
	if (gameosSdkIsGameOS())
		return GAMEOS_SDK_ALREADY_IN_GAMEOS;

	if (!opt || opt->size != (uint32_t)sizeof(*opt))
		return GAMEOS_SDK_ERR_INVALID_ARG;

	GameosSdkInstallResult res;
	memset(&res, 0, sizeof(res));

	int show_dialogs = ((opt->flags & GAMEOS_SDK_INSTALL_FLAG_NO_DIALOG) == 0u);

	/* 1. Locate bundled GameOS payloads */
	char payload_dir[256];
	if (!resolve_payload_dir(opt->payload_dir, payload_dir, sizeof(payload_dir))) {
		snprintf(res.error_msg, sizeof(res.error_msg),
		         "Bundled GameOS payload files were not found.");
		show_install_error_dialog(show_dialogs, opt, res.error_msg);
		if (out_res)
			*out_res = res;
		return GAMEOS_SDK_ERR_NO_PAYLOADS;
	}

	/* 2. Detect real (unspoofed) firmware and CEX/TOOL unit type */
	SdkFwInfo fw;
	detect_real_fw(&fw);
	res.total_count = fw.is_tool
		? (int)(ARRAY_LEN(s_tool_fw_payloads) + 1u)
		: (int)(ARRAY_LEN(s_cex_fw_payloads) + ARRAY_LEN(s_cex_shared_payloads));

	if (fw.is_tool && fw.supported)
		snprintf(res.fw_tag, sizeof(res.fw_tag), "%.10s-TOOL", fw.fw_tag);
	else
		snprintf(res.fw_tag, sizeof(res.fw_tag), "%.15s", fw.fw_tag);

	if (!fw.supported) {
		snprintf(res.error_msg, sizeof(res.error_msg),
		         "Unsupported real firmware (%s).\n\n"
		         "GameOS supports 3.60 and 3.65 CEX/TOOL.",
		         fw.fw_tag);
		show_install_error_dialog(show_dialogs, opt, res.error_msg);
		if (out_res)
			*out_res = res;
		return GAMEOS_SDK_ERR_UNSUPPORTED_FW;
	}

	/* 3. Interactive opt-in confirmation before writing to ur0: */
	if (show_dialogs) {
		char prompt[SCE_MSG_DIALOG_USER_MSG_SIZE];
		int  already_inst = gameosSdkIsInstalled();
		snprintf(prompt, sizeof(prompt),
		         "%s GameOS (%s)?\n\n"
		         "This will copy GameOS system files to ur0:gameos/ and "
		         "install ur0:tai/gameos_loader.skprx.",
		         already_inst ? "Reinstall / update" : "Install",
		         res.fw_tag);

		GameosSdkDialogChoice choice = gameos_sdk_run_msg_dialog(
			prompt,
			SCE_MSG_DIALOG_BUTTON_TYPE_YESNO,
			opt->present_cb,
			opt->present_userdata);
		if (choice == GAMEOS_DIALOG_CHOICE_DECLINED) {
			if (out_res)
				*out_res = res;
			return GAMEOS_SDK_ERR_CANCELED;
		}
		if (choice != GAMEOS_DIALOG_CHOICE_ACCEPTED) {
			if (out_res)
				*out_res = res;
			return GAMEOS_SDK_ERR_DIALOG_FAILED;
		}
	}

	/* 4. Create destination directories and copy firmware-matched payloads */
	int mk_ret = sceIoMkdir(UR0_DIR, 0777);
	if (mk_ret == SCE_ERRNO_EACCES) {
		snprintf(res.error_msg, sizeof(res.error_msg),
		         "No permission to write to ur0:.\n\n"
		         "This application must be built UNSAFE to install GameOS.");
		show_install_error_dialog(show_dialogs, opt, res.error_msg);
		if (out_res)
			*out_res = res;
		return GAMEOS_SDK_ERR_NO_PERMISSION;
	}

	sceIoMkdir(UR0_DIR "/kd", 0777);
	sceIoMkdir(UR0_DIR "/us", 0777);
	sceIoMkdir(UR0_TAI_DIR, 0777);

	uint8_t *copy_buf = (uint8_t *)malloc(COPY_BUF_SZ);
	if (!copy_buf) {
		snprintf(res.error_msg, sizeof(res.error_msg), "Insufficient memory.");
		show_install_error_dialog(show_dialogs, opt, res.error_msg);
		if (out_res)
			*out_res = res;
		return GAMEOS_SDK_ERR_NO_MEM;
	}

	int ret = install_payload_files(payload_dir, &fw, copy_buf, &res);
	free(copy_buf);
	if (ret != GAMEOS_SDK_OK) {
		if (ret == GAMEOS_SDK_ERR_NO_PERMISSION) {
			snprintf(res.error_msg, sizeof(res.error_msg),
			         "No permission to write to ur0:.\n\n"
			         "This application must be built UNSAFE to install GameOS.");
		}
		show_install_error_dialog(show_dialogs, opt, res.error_msg);
		if (out_res)
			*out_res = res;
		return ret;
	}

	/* 5. Clone & patch taihen.skprx for isolated ur0:gameos/tai.txt */
	res.taihen_ret = prepare_gameos_taihen(&res.taihen_hits);

	/* 6. Record installed FW target + payload sync stamp and flush ur0: */
	char fw_line[32];
	snprintf(fw_line, sizeof(fw_line), "%s\n", fw.fw_tag);
	write_text_file(FW_TARGET_PATH, fw_line);

	char stamp_src[320];
	char app_stamp[128];
	snprintf(stamp_src, sizeof(stamp_src), "%s/sync_stamp.txt", payload_dir);
	if (read_small_text(stamp_src, app_stamp, sizeof(app_stamp)) > 0)
		write_text_file(UR0_DIR "/.sync_stamp", app_stamp);

	sceIoSync("ur0:", 0);

	res.ok              = 1;
	res.reboot_required = gameosSdkIsLoaderActive(NULL) ? 0 : 1;

	/* 7. Detect active taiHEN config (ux0:tai priority over ur0:tai) and prompt to edit */
	GameosSdkTaihenConfigInfo tcfg;
	memset(&tcfg, 0, sizeof(tcfg));
	int inspect_ret = gameosSdkInspectTaihenConfig(&tcfg);
	if (tcfg.config_path[0] != '\0')
		snprintf(res.taihen_cfg_path, sizeof(res.taihen_cfg_path), "%s", tcfg.config_path);
	else
		snprintf(res.taihen_cfg_path, sizeof(res.taihen_cfg_path), "%s", GAMEOS_TAIHEN_UR0_CFG);

	const char *cfg_p = res.taihen_cfg_path;
	const char *dir_p = (tcfg.dir_path[0] != '\0') ? tcfg.dir_path : GAMEOS_TAIHEN_UR0_DIR;

	if (inspect_ret == GAMEOS_SDK_OK && tcfg.has_loader_entry && tcfg.loader_file_exists) {
		res.taihen_cfg_already = 1;
	} else if (show_dialogs && inspect_ret == GAMEOS_SDK_OK && !tcfg.has_loader_entry) {
		char ask_msg[SCE_MSG_DIALOG_USER_MSG_SIZE];
		if (tcfg.exists) {
			snprintf(ask_msg, sizeof(ask_msg),
			         "GameOS (%s) has been installed.\n\n"
			         "Automatically edit %s to add %s under *KERNEL?\n\n"
			         "A backup of your original config will be saved in %s/.",
			         res.fw_tag, cfg_p, GAMEOS_TAIHEN_LOADER_ENTRY, dir_p);
		} else {
			snprintf(ask_msg, sizeof(ask_msg),
			         "GameOS (%s) has been installed.\n\n"
			         "No taiHEN config.txt was found. Create %s with %s under *KERNEL?",
			         res.fw_tag, cfg_p, GAMEOS_TAIHEN_LOADER_ENTRY);
		}

		GameosSdkDialogChoice edit_choice = gameos_sdk_run_msg_dialog(
			ask_msg,
			SCE_MSG_DIALOG_BUTTON_TYPE_YESNO,
			opt->present_cb,
			opt->present_userdata);

		if (edit_choice == GAMEOS_DIALOG_CHOICE_ACCEPTED) {
			int already = 0;
			int er = gameosSdkConfigureTaihenConfig(
				&tcfg, res.taihen_bak_path, sizeof(res.taihen_bak_path), &already);

			char done_msg[SCE_MSG_DIALOG_USER_MSG_SIZE];
			if (er == GAMEOS_SDK_OK) {
				res.taihen_cfg_edited  = already ? 0 : 1;
				res.taihen_cfg_already = already;
				if (res.taihen_bak_path[0] != '\0') {
					snprintf(done_msg, sizeof(done_msg),
					         "Updated %s.\n\n"
					         "Original config backed up to:\n%s\n\n"
					         "Restart your system to activate GameOS.",
					         cfg_p, res.taihen_bak_path);
				} else {
					snprintf(done_msg, sizeof(done_msg),
					         "Updated %s with %s under *KERNEL.\n\n"
					         "Restart your system to activate GameOS.",
					         cfg_p, GAMEOS_TAIHEN_LOADER_ENTRY);
				}
			} else {
				snprintf(done_msg, sizeof(done_msg),
				         "Failed to update %s.\n\n"
				         "No changes were made. Please add %s under *KERNEL manually "
				         "and restart your system.",
				         cfg_p, GAMEOS_TAIHEN_LOADER_ENTRY);
			}
			gameos_sdk_run_msg_dialog(
				done_msg, SCE_MSG_DIALOG_BUTTON_TYPE_OK,
				opt->present_cb, opt->present_userdata);
		} else if (edit_choice == GAMEOS_DIALOG_CHOICE_DECLINED) {
			char man_msg[SCE_MSG_DIALOG_USER_MSG_SIZE];
			snprintf(man_msg, sizeof(man_msg),
			         "No changes were made to %s.\n\n"
			         "Add %s under *KERNEL in %s and restart your system to activate GameOS.",
			         cfg_p, GAMEOS_TAIHEN_LOADER_ENTRY, cfg_p);
			gameos_sdk_run_msg_dialog(
				man_msg, SCE_MSG_DIALOG_BUTTON_TYPE_OK,
				opt->present_cb, opt->present_userdata);
		}
	} else if (!show_dialogs &&
	           (opt->flags & GAMEOS_SDK_INSTALL_FLAG_EDIT_TAIHEN_CFG) != 0u) {
		int already = 0;
		int er = gameosSdkConfigureTaihenConfig(
			&tcfg, res.taihen_bak_path, sizeof(res.taihen_bak_path), &already);
		if (er == GAMEOS_SDK_OK) {
			res.taihen_cfg_edited  = already ? 0 : 1;
			res.taihen_cfg_already = already;
		}
	}

	/* Final notice when taiHEN already had the entry (or couldn't be inspected) */
	if (show_dialogs && (res.taihen_cfg_already || inspect_ret != GAMEOS_SDK_OK)) {
		char done_msg[SCE_MSG_DIALOG_USER_MSG_SIZE];
		if (!res.reboot_required) {
			snprintf(done_msg, sizeof(done_msg),
			         "GameOS (%s) has been installed.", res.fw_tag);
		} else if (res.taihen_cfg_already) {
			snprintf(done_msg, sizeof(done_msg),
			         "GameOS (%s) has been installed.\n\n"
			         "%s is already listed in %s.\n\n"
			         "Restart your system to activate GameOS.",
			         res.fw_tag, GAMEOS_TAIHEN_LOADER_ENTRY, cfg_p);
		} else {
			snprintf(done_msg, sizeof(done_msg),
			         "GameOS (%s) has been installed.\n\n"
			         "Add %s under *KERNEL in %s and restart your system.",
			         res.fw_tag, GAMEOS_TAIHEN_LOADER_ENTRY, cfg_p);
		}
		gameos_sdk_run_msg_dialog(
			done_msg, SCE_MSG_DIALOG_BUTTON_TYPE_OK,
			opt->present_cb, opt->present_userdata);
	}

	/* Optional reboot prompt when caller opted in and loader is not yet active */
	if (show_dialogs &&
	    res.reboot_required &&
	    (opt->flags & GAMEOS_SDK_INSTALL_FLAG_PROMPT_REBOOT) != 0u &&
	    (res.taihen_cfg_edited || res.taihen_cfg_already)) {
		GameosSdkDialogChoice rb = gameos_sdk_run_msg_dialog(
			"Restart your PS Vita now to activate GameOS?",
			SCE_MSG_DIALOG_BUTTON_TYPE_YESNO,
			opt->present_cb,
			opt->present_userdata);
		if (rb == GAMEOS_DIALOG_CHOICE_ACCEPTED)
			scePowerRequestColdReset();
	}

	if (out_res)
		*out_res = res;

	return GAMEOS_SDK_OK;
}

int gameosSdkInstall(const char *payload_dir)
{
	GameosSdkInstallOptions opt;
	gameosSdkInstallOptionsInit(&opt);
	opt.payload_dir = payload_dir;
	return gameosSdkInstallEx(&opt, NULL);
}
