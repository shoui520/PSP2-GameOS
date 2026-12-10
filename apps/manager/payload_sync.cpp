/* SPDX-License-Identifier: GPL-3.0-or-later */

#include "payload_sync.h"

extern "C" {
#include "../../include/gameos_shared.h"
}

#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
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

/* SELF header offsets and bounds for taihen.skprx patching */
enum {
	TAIHEN_MIN_SIZE       = 0x1000,
	TAIHEN_MAX_SIZE       = 256 * 1024,
	TAIHEN_MAX_SEG0_SIZE  = 512 * 1024,
	TAIHEN_ALIGN_MASK     = 0x0F,

	SELF_ATTR_FSELF       = 0x80,
	SELF_OFF_FILE_SIZE    = 0x20,
	SELF_OFF_PHDR         = 0x48,
	SELF_OFF_SEC          = 0x58,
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

static const char *const s_payload_files[] = {
	"nsbl.bin",
	"nsbl_net.bin",
	"boot_bundle.bin",
	"boot_bundle_venezia.bin",
	"boot_bundle_net.bin",
	"boot_bundle_venezia_net.bin",
	"appmgr.skprx",
	"gameos.skprx",
	"gameos_stubs.skprx",
	"psp2config.txt",
	"psp2cfg_n.txt",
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
	"kd/net_ps_stub.skprx",
	"kd/sysmodule.skprx",
	"kd/sysmodule_net.skprx",
	"kd/vshbridge.skprx",
	"us/libnetctl.suprx",
	"us/libshellsvc.suprx",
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

#define NUM_PAYLOADS	((int)(sizeof(s_payload_files) / sizeof(s_payload_files[0])))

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

static int is_loader_stub_linked(void)
{
	const uint32_t *insns = (const uint32_t *)((uintptr_t)gameosLoaderGetStatus & ~1u);
	return (insns[0] & ARM_MOVW_R12_MASK) == ARM_MOVW_R12_OPCODE;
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

static int contains_ascii_ci(const char *haystack, const char *needle)
{
	if (!haystack || !needle || !needle[0])
		return 0;

	for (const char *h = haystack; *h; h++) {
		const char *a = h;
		const char *b = needle;

		while (*a && *b) {
			char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a + ('a' - 'A')) : *a;
			char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b + ('a' - 'A')) : *b;
			if (ca != cb)
				break;
			a++;
			b++;
		}

		if (*b == '\0')
			return 1;
	}

	return 0;
}

static void append_kernel_plugin_if_missing(
	const char *plugin_path,
	const char *match_name)
{
	SceIoStat st;
	if (sceIoGetstat(plugin_path, &st) < 0)
		return;

	char existing[2048];
	int len = read_small_text(UR0_DIR "/tai.txt", existing, sizeof(existing));
	if (len <= 0 || contains_ascii_ci(existing, match_name))
		return;

	const char *ksec = sce_paf_strstr(existing, "*KERNEL");
	if (!ksec)
		return;

	const char *eol = ksec;
	while (*eol && *eol != '\n')
		eol++;
	if (*eol == '\n')
		eol++;

	size_t head_len = (size_t)(eol - existing);
	size_t tail_len = (size_t)len - head_len;
	size_t add_len  = sce_paf_strlen(plugin_path) + 1u;

	char updated[2048];
	if (head_len + add_len + tail_len + 1u > sizeof(updated))
		return;

	sce_paf_memcpy(updated, existing, head_len);
	sce_paf_memcpy(updated + head_len, plugin_path, add_len - 1u);
	updated[head_len + add_len - 1u] = '\n';
	sce_paf_memcpy(updated + head_len + add_len, eol, tail_len);
	updated[head_len + add_len + tail_len] = '\0';

	write_text_file(UR0_DIR "/tai.txt", updated);
}

static void ensure_gameos_tai_config(void)
{
	static const char *const default_plugins[] = {
		"ur0:tai/kubridge.skprx",
		"ur0:tai/fd_fix.skprx",
		"ur0:tai/CapUnlocker.skprx",
	};

	SceIoStat st;
	if (sceIoGetstat(UR0_DIR "/tai.txt", &st) >= 0) {
		append_kernel_plugin_if_missing("ur0:tai/CapUnlocker.skprx", "capunlocker.skprx");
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

static int patch_taihen_seg0(
	uint8_t *buf,
	uint32_t orig_sz,
	uint64_t sec_off,
	uint8_t *seg0,
	uint32_t p_filesz,
	uint64_t s0_off,
	uint64_t s0_sz,
	uint64_t s0_comp,
	int *patched_out)
{
	if (s0_comp == SELF_COMP_ZLIB) {
		int32_t inflated = paf::compress::Decompress(
			seg0, (size_t)p_filesz,
			buf + (uint32_t)s0_off, (size_t)s0_sz,
			paf::compress::DecompressType_Zlib);
		if (inflated != (int32_t)p_filesz)
			return TAIHEN_ERR_DECOMPRESS;
	} else if (s0_comp == SELF_COMP_NONE && s0_sz == p_filesz) {
		sce_paf_memcpy(seg0, buf + (uint32_t)s0_off, p_filesz);
	} else {
		return TAIHEN_ERR_BAD_COMP;
	}

	static const char old_ux0[] = "ux0:tai/config.txt";
	static const char old_ur0[] = "ur0:tai/config.txt";
	static const char new_cfg[] = "ur0:gameos/tai.txt";
	const size_t slen = sizeof(new_cfg);
	int hits = 0;

	if (p_filesz >= slen) {
		for (uint32_t i = 0; i <= p_filesz - (uint32_t)slen; i++) {
			if (sce_paf_memcmp(seg0 + i, old_ux0, slen) != 0 &&
			    sce_paf_memcmp(seg0 + i, old_ur0, slen) != 0)
				continue;

			sce_paf_memcpy(seg0 + i, new_cfg, slen);
			hits++;
		}
	}

	if (hits < 1)
		return TAIHEN_ERR_NO_PATTERN;

	uint32_t new_off   = (orig_sz + TAIHEN_ALIGN_MASK) & ~TAIHEN_ALIGN_MASK;
	uint32_t new_total = new_off + p_filesz;
	uint32_t pad_len   = new_off - orig_sz;
	uint8_t  pad[16];
	sce_paf_memset(pad, 0, sizeof(pad));

	wr64(buf + SELF_OFF_FILE_SIZE,                 (uint64_t)new_total);
	wr64(buf + (uint32_t)sec_off + SEC_OFF_OFFSET, (uint64_t)new_off);
	wr64(buf + (uint32_t)sec_off + SEC_OFF_SIZE,   (uint64_t)p_filesz);
	wr64(buf + (uint32_t)sec_off + SEC_OFF_COMP,   (uint64_t)SELF_COMP_NONE);

	SceUID out = sceIoOpen(
		UR0_DIR "/taihen.skprx", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
	if (out < 0)
		return out;

	int ok = (sceIoWrite(out, buf, orig_sz) == (int)orig_sz) &&
	         (pad_len == 0 || sceIoWrite(out, pad, pad_len) == (int)pad_len) &&
	         (sceIoWrite(out, seg0, p_filesz) == (int)p_filesz);
	sceIoClose(out);

	if (!ok)
		return TAIHEN_ERR_WRITE;

	*patched_out = hits;
	ensure_gameos_tai_config();
	return TAIHEN_OK;
}

static int patch_taihen_image(uint8_t *buf, uint32_t orig_sz, int *patched_out)
{
	SceUID fd = sceIoOpen("ur0:tai/taihen.skprx", SCE_O_RDONLY, 0);
	if (fd < 0)
		return fd;

	int r = sceIoRead(fd, buf, orig_sz);
	sceIoClose(fd);
	if (r != (int)orig_sz)
		return TAIHEN_ERR_SHORT_READ;

	if (sce_paf_memcmp(buf, "SCE\0", 4) != 0 || (buf[8] & SELF_ATTR_FSELF) == 0)
		return TAIHEN_ERR_NOT_FSELF;

	uint64_t phdr_off = rd64(buf + SELF_OFF_PHDR);
	uint64_t sec_off  = rd64(buf + SELF_OFF_SEC);
	if (phdr_off + PHDR_ENTRY_SIZE > orig_sz || sec_off + SEC_ENTRY_SIZE > orig_sz)
		return TAIHEN_ERR_BAD_HEADER;

	uint32_t p_filesz = rd32(buf + (uint32_t)phdr_off + PHDR_OFF_FILESZ);
	uint64_t s0_off   = rd64(buf + (uint32_t)sec_off  + SEC_OFF_OFFSET);
	uint64_t s0_sz    = rd64(buf + (uint32_t)sec_off  + SEC_OFF_SIZE);
	uint64_t s0_comp  = rd64(buf + (uint32_t)sec_off  + SEC_OFF_COMP);
	if (p_filesz == 0 || p_filesz > TAIHEN_MAX_SEG0_SIZE || s0_off + s0_sz > orig_sz)
		return TAIHEN_ERR_BAD_SEG;

	uint8_t *seg0 = (uint8_t *)sce_paf_malloc(p_filesz);
	if (!seg0)
		return TAIHEN_ERR_SEG_ALLOC;

	int ret = patch_taihen_seg0(
		buf, orig_sz, sec_off, seg0, p_filesz, s0_off, s0_sz, s0_comp, patched_out);
	sce_paf_free(seg0);
	return ret;
}

/* clone ur0:tai/taihen.skprx and rewrite its config path to ur0:gameos/tai.txt */
static int prepare_gameos_taihen(int *patched_out)
{
	*patched_out = 0;

	SceIoStat st;
	if (sceIoGetstat("ur0:tai/taihen.skprx", &st) < 0)
		return TAIHEN_ERR_STAT;
	if (st.st_size < TAIHEN_MIN_SIZE || st.st_size > TAIHEN_MAX_SIZE)
		return TAIHEN_ERR_BAD_SIZE;

	uint32_t orig_sz = (uint32_t)st.st_size;
	uint8_t *buf     = (uint8_t *)sce_paf_malloc(orig_sz);
	if (!buf)
		return TAIHEN_ERR_NO_MEM;

	int ret = patch_taihen_image(buf, orig_sz, patched_out);
	sce_paf_free(buf);
	return ret;
}

int gameos_is_profile_installed(GameosProfile profile)
{
	if ((unsigned)profile >= (unsigned)GAMEOS_PROFILE_COUNT)
		return 0;

	const ProfileSpec &spec = s_profile_specs[profile];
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

	SceIoStat st;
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

static int install_payload_files(uint8_t *copy_buf, GameosInstallResult *res)
{
	for (int i = 0; i < NUM_PAYLOADS; i++) {
		char src[128], dst[128];
		sce_paf_snprintf(src, sizeof(src), "app0:data/%s", s_payload_files[i]);
		sce_paf_snprintf(dst, sizeof(dst), "%s/%s", UR0_DIR, s_payload_files[i]);

		int r = copy_file(src, dst, copy_buf, COPY_BUF_SZ);
		if (r < 0) {
			sce_paf_snprintf(
				res->error_msg, sizeof(res->error_msg),
				"Failed to install %s (0x%08X).", s_payload_files[i], r);
			return r;
		}
		res->copied_count++;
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
	res.total_count = NUM_PAYLOADS;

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

	int ret = install_payload_files(copy_buf, &res);
	sce_paf_free(copy_buf);
	if (ret < 0) {
		if (out)
			*out = res;
		return ret;
	}

	res.taihen_ret = prepare_gameos_taihen(&res.taihen_hits);

	char app_stamp[128];
	if (read_small_text("app0:data/sync_stamp.txt", app_stamp, sizeof(app_stamp)) > 0)
		write_text_file(UR0_DIR "/.sync_stamp", app_stamp);

	res.ok = 1;
	if (out)
		*out = res;
	return SYNC_OK;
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

	if (!gameos_is_profile_installed(profile)) {
		sce_paf_snprintf(
			err_buf, err_sz,
			"GameOS files for this profile are missing.\n\nReinstall GameOS from [Manage GameOS] first.");
		return SYNC_ERR_NOT_INSTALLED;
	}

	if (!is_loader_stub_linked()) {
		sce_paf_snprintf(
			err_buf, err_sz,
			"The GameOS kernel plugin is not active.\n\n"
			"Add ur0:tai/gameos_loader.skprx under *KERNEL in ur0:tai/config.txt "
			"and restart your system.");
		return SYNC_ERR_LOADER_INACTIVE;
	}

	SceIoStat st;
	if (sceIoGetstat(self_path, &st) < 0) {
		sce_paf_snprintf(err_buf, err_sz, "The selected application could not be found.");
		return SYNC_ERR_TARGET_MISSING;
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

	sce_paf_snprintf(req.nsbl_path,   sizeof(req.nsbl_path),   "%s", spec.nsbl_path);
	sce_paf_snprintf(req.bundle_path, sizeof(req.bundle_path), "%s", spec.bundle_path);

	return gameosLoaderBoot(&req);
}
