// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * GameOS Booter SDK runtime detection and warm-boot helpers
 *
 * Copyright (C) 2026 shoui520
 */

#include "../include/gameos_sdk.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <psp2/appmgr.h>
#include <psp2/common_dialog.h>
#include <psp2/display.h>
#include <psp2/gxm.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/message_dialog.h>

#define ARRAY_LEN(arr)				(sizeof(arr) / sizeof((arr)[0]))

/* Storage paths and kernel loader boot mode */
#define BOOT_CFG_PATH				"ur0:gameos/boot.cfg"
#define BOOT_CFG_SYNC_DEV			"ur0:"
#define BOOT_MODE_DEFAULT			1u

/*
 * Weak syscall stub resolution check:
 * SceKernelModulemgr patches resolved ARM syscall stubs to start with
 * `MOVW r12, #syscall_num` (0xE30?C???). Clearing bit 0 strips any Thumb
 * interworking indicator before reading the 32-bit ARM instruction word.
 */
#define ARM_THUMB_BIT_MASK			((uintptr_t)1u)
#define ARM_MOVW_R12_MASK			0xFFF0F000u
#define ARM_MOVW_R12_OPCODE			0xE300C000u

/* SCE status / errno values not exposed uniformly across VitaSDK headers */
#define SCE_RESULT_OK				0
#define SCE_ERRNO_EACCES			((int)0x8001000Du)

/* Memory unit constants and fallback GameOS detection threshold (> 365 MiB stock ceiling) */
#define BYTES_PER_KIB				1024u
#define BYTES_PER_MIB				(BYTES_PER_KIB * BYTES_PER_KIB)
#define FALLBACK_GAMEOS_MAIN_MIB	384u
#define FALLBACK_GAMEOS_MAIN_BYTES	(FALLBACK_GAMEOS_MAIN_MIB * BYTES_PER_MIB)

/* Profile memory partition budgets (MiB) */
enum {
	MAIN_MIB_DEFAULT         = 482,
	MAIN_MIB_VENEZIA         = 457,
	MAIN_MIB_NETWORK         = 480,
	MAIN_MIB_VENEZIA_NETWORK = 455,

	PHYCONT_MIB_MINIMAL      = 1,
	PHYCONT_MIB_VENEZIA      = 26,

	KD_MIB_DEFAULT           = 24,
	KD_MIB_NETWORK           = 26,

	CDRAM_MIB_FULL           = 128,

	FEATURE_OFF              = 0,
	FEATURE_ON               = 1,
};

/* SceAppMgr, I/O, and string buffer constants */
enum {
	APPMGR_PID_SELF          = 0,
	APPMGR_PARAM_TITLE       = 9,
	APPMGR_PARAM_SHORT_TITLE = 10,
	APPMGR_PARAM_TITLE_ID    = 12,

	TITLE_ID_LEN             = 9,
	TITLE_ID_BUF_MAX         = 16,
	TITLE_BUF_MAX            = 256,
	BOOT_PATH_MAX            = 128,
	SELF_PATH_MAX            = 256,
	BOOT_CFG_LINE_OVERHEAD   = 2,	/* trailing '\n' + NUL terminator */
	BOOT_CFG_LINE_MAX        = SELF_PATH_MAX + BOOT_CFG_LINE_OVERHEAD,

	BOOT_CFG_FILE_MODE       = 0666,
	IO_SYNC_FLAG_NONE        = 0,
	ASCII_PRINTABLE_MIN      = 0x20,

	LOADER_PROFILE_INSTALLED = 1,
	INVALID_UID              = -1,
};

/* Transient stock-OS SceGxm / SceCommonDialog framebuffer geometry */
enum {
	DIALOG_FB_COUNT          = 2,
	DIALOG_FB_INIT_FRONT     = 0,
	DIALOG_FB_INIT_BACK      = 1,
	DIALOG_FB_STEP           = 1,

	DIALOG_FB_WIDTH          = 960,
	DIALOG_FB_HEIGHT         = 544,
	DIALOG_FB_STRIDE         = 960,
	DIALOG_FB_BPP            = 4,
	DIALOG_FB_RAW_BYTES      = DIALOG_FB_STRIDE * DIALOG_FB_HEIGHT * DIALOG_FB_BPP,
	DIALOG_CDRAM_ALIGN_KIB   = 256,
	DIALOG_CDRAM_ALIGN_BYTES = DIALOG_CDRAM_ALIGN_KIB * (int)BYTES_PER_KIB,
	DIALOG_FB_ALLOC_BYTES    = ((DIALOG_FB_RAW_BYTES + DIALOG_CDRAM_ALIGN_BYTES - 1) /
	                            DIALOG_CDRAM_ALIGN_BYTES) * DIALOG_CDRAM_ALIGN_BYTES,

	GXM_INIT_FLAGS_NONE      = 0,
};

typedef enum DialogChoice {
	DIALOG_CHOICE_ERROR    = -1,
	DIALOG_CHOICE_DECLINED =  0,
	DIALOG_CHOICE_ACCEPTED =  1,
} DialogChoice;

/* Kernel ABI struct matching GameosBootRequest in include/gameos_shared.h */
typedef struct GameosLoaderBootReq {
	uint32_t size;
	uint32_t mode;
	char     nsbl_path[BOOT_PATH_MAX];
	char     bundle_path[BOOT_PATH_MAX];
} GameosLoaderBootReq;

/* Payload passed through the SceGxm display queue to dialog_display_callback() */
typedef struct DialogDisplayData {
	void *address;
} DialogDisplayData;

/* Transient SceGxm double-buffer state owned while a stock-OS dialog is active */
typedef struct DialogGfxCtx {
	int               gxm_owned;
	SceUID            fb_uid[DIALOG_FB_COUNT];
	void             *fb_base[DIALOG_FB_COUNT];
	SceGxmSyncObject *sync[DIALOG_FB_COUNT];
	int               front_idx;
	int               back_idx;
} DialogGfxCtx;

/* Weak kernel syscall imports defined in gameos_stubs.S */
extern int      gameosLoaderBoot(const GameosLoaderBootReq *req);
extern int      gameosLoaderGetStatus(uint32_t *out_version);
extern int      gameosLoaderCheckProfile(uint32_t profile);
extern int      gameosLoaderWriteBootCfg(const char *self_path);
extern uint32_t gameosRuntimeGetVersion(void);

/* Static profile table indexed by GameosProfile */
static const GameosSdkProfileInfo s_profiles[GAMEOS_PROFILE_COUNT] = {
	[GAMEOS_PROFILE_DEFAULT] = {
		.profile     = GAMEOS_PROFILE_DEFAULT,
		.name        = "Default (Max RAM)",
		.short_name  = "Default",
		.nsbl_path   = "ur0:gameos/nsbl.bin",
		.bundle_path = "ur0:gameos/boot_bundle.bin",
		.config_path = "ur0:gameos/psp2config.txt",
		.main_mib    = MAIN_MIB_DEFAULT,
		.phycont_mib = PHYCONT_MIB_MINIMAL,
		.kd_mib      = KD_MIB_DEFAULT,
		.cdram_mib   = CDRAM_MIB_FULL,
		.has_venezia = FEATURE_OFF,
		.has_network = FEATURE_OFF,
	},
	[GAMEOS_PROFILE_VENEZIA] = {
		.profile     = GAMEOS_PROFILE_VENEZIA,
		.name        = "Venezia (Hardware Video)",
		.short_name  = "Venezia",
		.nsbl_path   = "ur0:gameos/nsbl.bin",
		.bundle_path = "ur0:gameos/boot_bundle_venezia.bin",
		.config_path = "ur0:gameos/psp2config.txt",
		.main_mib    = MAIN_MIB_VENEZIA,
		.phycont_mib = PHYCONT_MIB_VENEZIA,
		.kd_mib      = KD_MIB_DEFAULT,
		.cdram_mib   = CDRAM_MIB_FULL,
		.has_venezia = FEATURE_ON,
		.has_network = FEATURE_OFF,
	},
	[GAMEOS_PROFILE_NETWORK] = {
		.profile     = GAMEOS_PROFILE_NETWORK,
		.name        = "Networking (SceNetPs)",
		.short_name  = "Networking",
		.nsbl_path   = "ur0:gameos/nsbl_net.bin",
		.bundle_path = "ur0:gameos/boot_bundle_net.bin",
		.config_path = "ur0:gameos/psp2cfg_n.txt",
		.main_mib    = MAIN_MIB_NETWORK,
		.phycont_mib = PHYCONT_MIB_MINIMAL,
		.kd_mib      = KD_MIB_NETWORK,
		.cdram_mib   = CDRAM_MIB_FULL,
		.has_venezia = FEATURE_OFF,
		.has_network = FEATURE_ON,
	},
	[GAMEOS_PROFILE_VENEZIA_NETWORK] = {
		.profile     = GAMEOS_PROFILE_VENEZIA_NETWORK,
		.name        = "Venezia + Networking",
		.short_name  = "Venezia+Net",
		.nsbl_path   = "ur0:gameos/nsbl_net.bin",
		.bundle_path = "ur0:gameos/boot_bundle_venezia_net.bin",
		.config_path = "ur0:gameos/psp2cfg_n.txt",
		.main_mib    = MAIN_MIB_VENEZIA_NETWORK,
		.phycont_mib = PHYCONT_MIB_VENEZIA,
		.kd_mib      = KD_MIB_NETWORK,
		.cdram_mib   = CDRAM_MIB_FULL,
		.has_venezia = FEATURE_ON,
		.has_network = FEATURE_ON,
	},
};

/* ============================================================================
 * Syscall stub inspection and userspace filesystem fallback
 * ============================================================================ */

/*
 * Inspects the first 32-bit ARM instruction at a weak syscall stub to test
 * whether SceKernelModulemgr resolved it to `MOVW r12, #syscall_num`.
 */
static int is_syscall_stub_linked(uintptr_t fn_addr)
{
	const uint32_t *insns = (const uint32_t *)(fn_addr & ~ARM_THUMB_BIT_MASK);
	return (insns[0] & ARM_MOVW_R12_MASK) == ARM_MOVW_R12_OPCODE;
}

/*
 * Checks a file's existence and non-zero size via userspace SceIofilemgr.
 * Records SCE_ERRNO_EACCES in *out_eacces so SAFE callers can distinguish
 * sandbox denial from a genuinely absent payload.
 */
static int file_exists_user(const char *path, int *out_eacces)
{
	SceIoStat st;
	int ret = sceIoGetstat(path, &st);
	if (ret < SCE_RESULT_OK) {
		if (ret == SCE_ERRNO_EACCES && out_eacces)
			*out_eacces = 1;
		return 0;
	}

	return (st.st_size > 0) ? 1 : 0;
}

/*
 * Verifies every path in a static array via file_exists_user().
 */
static int file_list_exists_user(
	const char *const *paths,
	size_t count,
	int *out_eacces)
{
	for (size_t i = 0; i < count; i++) {
		if (!file_exists_user(paths[i], out_eacces))
			return 0;
	}

	return 1;
}

/*
 * Fallback profile check used when gameosLoaderCheckProfile() is not linked
 * (either gameos_loader.skprx is absent or an older v1.0 plugin is active).
 */
static int check_profile_files_user(const GameosSdkProfileInfo *info, int *out_eacces)
{
	static const char *const common_files[] = {
		"ur0:gameos/appmgr.skprx",
		"ur0:gameos/gameos.skprx",
		"ur0:gameos/gameos_stubs.skprx",
		"ur0:gameos/kd/power.skprx",
	};

	static const char *const net_files[] = {
		"ur0:gameos/kd/net_ps.skprx",
		"ur0:gameos/kd/sysmodule_net.skprx",
		"ur0:gameos/us/libnetctl.suprx",
	};

	if (out_eacces)
		*out_eacces = 0;

	if (!file_exists_user(info->nsbl_path, out_eacces) ||
	    !file_exists_user(info->bundle_path, out_eacces) ||
	    !file_exists_user(info->config_path, out_eacces))
		return 0;

	if (!file_list_exists_user(common_files, ARRAY_LEN(common_files), out_eacces))
		return 0;

	if (info->has_network &&
	    !file_list_exists_user(net_files, ARRAY_LEN(net_files), out_eacces))
		return 0;

	return 1;
}

/* ============================================================================
 * Application title, SELF path, and boot.cfg helpers
 * ============================================================================ */

/*
 * Collapses whitespace/newlines (common in multi-line param.sfo TITLE entries)
 * into single ASCII spaces and strips non-printable control characters.
 */
static void sanitize_game_name(char *dst, size_t dst_sz, const char *src)
{
	if (!dst || dst_sz == 0)
		return;

	dst[0] = '\0';
	if (!src)
		return;

	size_t out     = 0;
	int prev_space = 1;

	for (size_t i = 0; src[i] != '\0' && out + 1 < dst_sz; i++) {
		unsigned char c = (unsigned char)src[i];

		if (c == '\r' || c == '\n' || c == '\t' || c == ' ') {
			if (!prev_space) {
				dst[out++] = ' ';
				prev_space = 1;
			}
			continue;
		}

		if (c < (unsigned char)ASCII_PRINTABLE_MIN)
			continue;

		prev_space = 0;
		dst[out++] = (char)c;
	}

	while (out > 0 && dst[out - 1] == ' ')
		out--;

	dst[out] = '\0';
}

/*
 * Resolves the human-readable application title for the boot confirmation
 * dialog, trying override_name first, then SceAppMgr TITLE / STITLE / TITLE_ID.
 */
static void resolve_game_name(const char *override_name, char *out_name, size_t out_sz)
{
	if (override_name && override_name[0] != '\0') {
		sanitize_game_name(out_name, out_sz, override_name);
		if (out_name[0] != '\0')
			return;
	}

	static const int param_ids[] = {
		APPMGR_PARAM_TITLE,
		APPMGR_PARAM_SHORT_TITLE,
		APPMGR_PARAM_TITLE_ID,
	};

	char raw[TITLE_BUF_MAX];
	for (size_t i = 0; i < ARRAY_LEN(param_ids); i++) {
		memset(raw, 0, sizeof(raw));
		if (sceAppMgrAppParamGetString(APPMGR_PID_SELF, param_ids[i], raw, sizeof(raw)) < SCE_RESULT_OK)
			continue;

		sanitize_game_name(out_name, out_sz, raw);
		if (out_name[0] != '\0')
			return;
	}

	snprintf(out_name, out_sz, "this application");
}

/*
 * Builds `ux0:app/<TITLEID>/eboot.bin` from the caller's 9-character Title ID.
 */
static int resolve_self_eboot_path(char *out_path, size_t out_sz)
{
	char titleid[TITLE_ID_BUF_MAX];
	memset(titleid, 0, sizeof(titleid));

	if (sceAppMgrAppParamGetString(
		    APPMGR_PID_SELF, APPMGR_PARAM_TITLE_ID, titleid, sizeof(titleid)) < SCE_RESULT_OK)
		return GAMEOS_SDK_ERR_TITLE_ID;

	if (strlen(titleid) != (size_t)TITLE_ID_LEN)
		return GAMEOS_SDK_ERR_TITLE_ID;

	int len = snprintf(out_path, out_sz, "ux0:app/%s/eboot.bin", titleid);
	if (len <= 0 || (size_t)len >= out_sz)
		return GAMEOS_SDK_ERR_TITLE_ID;

	return GAMEOS_SDK_OK;
}

/*
 * Writes the target SELF path to `ur0:gameos/boot.cfg`.
 * Prefers kernel-mode `gameosLoaderWriteBootCfg()` so SAFE homebrews bypass
 * userspace `ur0:` sandboxing; falls back to direct `sceIoOpen()` for UNSAFE
 * callers running against older v1.0 `gameos_loader.skprx`.
 */
static int write_boot_cfg(const char *self_path)
{
	if (is_syscall_stub_linked((uintptr_t)gameosLoaderWriteBootCfg)) {
		return (gameosLoaderWriteBootCfg(self_path) == SCE_RESULT_OK)
			? GAMEOS_SDK_OK
			: GAMEOS_SDK_ERR_CFG_WRITE;
	}

	SceUID fd = sceIoOpen(
		BOOT_CFG_PATH,
		SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC,
		BOOT_CFG_FILE_MODE);
	if (fd < SCE_RESULT_OK)
		return GAMEOS_SDK_ERR_CFG_WRITE;

	char line[BOOT_CFG_LINE_MAX];
	int len = snprintf(line, sizeof(line), "%s\n", self_path);
	if (len <= 0 || (size_t)len >= sizeof(line)) {
		sceIoClose(fd);
		return GAMEOS_SDK_ERR_INVALID_ARG;
	}

	int written = sceIoWrite(fd, line, (SceSize)len);
	sceIoClose(fd);
	sceIoSync(BOOT_CFG_SYNC_DEV, IO_SYNC_FLAG_NONE);

	if (written != len)
		return GAMEOS_SDK_ERR_CFG_WRITE;

	return GAMEOS_SDK_OK;
}

/* ============================================================================
 * Stock-OS SceCommonDialog and transient SceGxm presenter
 * ============================================================================ */

/*
 * SceGxm display queue callback executed on the GXM display thread once the
 * SGX fragment pass for the back buffer finishes.
 */
static void dialog_display_callback(const void *callback_data)
{
	const DialogDisplayData *data = (const DialogDisplayData *)callback_data;

	SceDisplayFrameBuf fb;
	memset(&fb, 0, sizeof(fb));
	fb.size        = sizeof(fb);
	fb.base        = data->address;
	fb.pitch       = DIALOG_FB_STRIDE;
	fb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
	fb.width       = DIALOG_FB_WIDTH;
	fb.height      = DIALOG_FB_HEIGHT;

	sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME);
	sceDisplayWaitVblankStart();
}

/*
 * Releases all CDRAM framebuffers, GXM sync objects, and SceGxm ownership
 * acquired by dialog_gfx_init() so callers can initialize VitaGL/GXM cleanly
 * afterwards if the user declines GameOS boot.
 */
static void dialog_gfx_destroy(DialogGfxCtx *gfx)
{
	if (!gfx)
		return;

	if (gfx->gxm_owned)
		sceGxmDisplayQueueFinish();

	sceDisplaySetFrameBuf(NULL, SCE_DISPLAY_SETBUF_NEXTFRAME);
	sceDisplayWaitVblankStart();

	for (int i = 0; i < DIALOG_FB_COUNT; i++) {
		if (gfx->sync[i]) {
			sceGxmSyncObjectDestroy(gfx->sync[i]);
			gfx->sync[i] = NULL;
		}
		if (gfx->fb_base[i]) {
			sceGxmUnmapMemory(gfx->fb_base[i]);
			gfx->fb_base[i] = NULL;
		}
		if (gfx->fb_uid[i] >= SCE_RESULT_OK) {
			sceKernelFreeMemBlock(gfx->fb_uid[i]);
			gfx->fb_uid[i] = INVALID_UID;
		}
	}

	if (gfx->gxm_owned) {
		sceGxmTerminate();
		gfx->gxm_owned = 0;
	}
}

/*
 * Allocates, GPU-maps, clears, and attaches a sync object to one CDRAM
 * display buffer slot.
 */
static int dialog_gfx_alloc_slot(DialogGfxCtx *gfx, int slot)
{
	SceUID uid = sceKernelAllocMemBlock(
		"GameosDialogFB",
		SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,
		DIALOG_FB_ALLOC_BYTES,
		NULL);
	if (uid < SCE_RESULT_OK)
		return GAMEOS_SDK_ERR_DIALOG_FAILED;

	gfx->fb_uid[slot] = uid;

	void *base = NULL;
	if (sceKernelGetMemBlockBase(uid, &base) < SCE_RESULT_OK || !base)
		return GAMEOS_SDK_ERR_DIALOG_FAILED;

	int map_ret = sceGxmMapMemory(
		base,
		DIALOG_FB_ALLOC_BYTES,
		SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE);
	if (map_ret < SCE_RESULT_OK)
		return GAMEOS_SDK_ERR_DIALOG_FAILED;

	gfx->fb_base[slot] = base;
	memset(base, 0, DIALOG_FB_RAW_BYTES);

	if (sceGxmSyncObjectCreate(&gfx->sync[slot]) < SCE_RESULT_OK)
		return GAMEOS_SDK_ERR_DIALOG_FAILED;

	return GAMEOS_SDK_OK;
}

/*
 * Initializes a self-contained double-buffered SceGxm display pipeline when
 * the caller has not provided its own present_cb.
 */
static int dialog_gfx_init(DialogGfxCtx *gfx)
{
	memset(gfx, 0, sizeof(*gfx));
	for (int i = 0; i < DIALOG_FB_COUNT; i++)
		gfx->fb_uid[i] = INVALID_UID;

	SceGxmInitializeParams gxm_params;
	memset(&gxm_params, 0, sizeof(gxm_params));
	gxm_params.flags                        = GXM_INIT_FLAGS_NONE;
	gxm_params.displayQueueMaxPendingCount  = DIALOG_FB_COUNT;
	gxm_params.displayQueueCallback         = dialog_display_callback;
	gxm_params.displayQueueCallbackDataSize = sizeof(DialogDisplayData);
	gxm_params.parameterBufferSize          = SCE_GXM_DEFAULT_PARAMETER_BUFFER_SIZE;

	int ret = sceGxmInitialize(&gxm_params);
	if (ret == SCE_RESULT_OK) {
		gfx->gxm_owned = 1;
	} else if (ret == (int)SCE_GXM_ERROR_ALREADY_INITIALIZED) {
		gfx->gxm_owned = 0;
	} else {
		return GAMEOS_SDK_ERR_DIALOG_FAILED;
	}

	for (int i = 0; i < DIALOG_FB_COUNT; i++) {
		if (dialog_gfx_alloc_slot(gfx, i) != GAMEOS_SDK_OK) {
			dialog_gfx_destroy(gfx);
			return GAMEOS_SDK_ERR_DIALOG_FAILED;
		}
	}

	gfx->front_idx = DIALOG_FB_INIT_FRONT;
	gfx->back_idx  = DIALOG_FB_INIT_BACK;
	return GAMEOS_SDK_OK;
}

/*
 * Clears the idle back buffer, composites SceCommonDialog into it, and flips
 * synchronously via the GXM display queue. Waiting on sceGxmDisplayQueueFinish()
 * guarantees the swapped buffer is idle before the next frame's CPU memset().
 */
static void dialog_gfx_present_frame(DialogGfxCtx *gfx)
{
	void *back_buf = gfx->fb_base[gfx->back_idx];
	memset(back_buf, 0, DIALOG_FB_RAW_BYTES);

	SceCommonDialogUpdateParam up;
	memset(&up, 0, sizeof(up));
	up.renderTarget.colorSurfaceData = back_buf;
	up.renderTarget.surfaceType      = SCE_GXM_COLOR_SURFACE_LINEAR;
	up.renderTarget.colorFormat      = SCE_GXM_COLOR_FORMAT_A8B8G8R8;
	up.renderTarget.width            = DIALOG_FB_WIDTH;
	up.renderTarget.height           = DIALOG_FB_HEIGHT;
	up.renderTarget.strideInPixels   = DIALOG_FB_STRIDE;
	up.displaySyncObject             = gfx->sync[gfx->back_idx];

	sceCommonDialogUpdate(&up);

	if (gfx->gxm_owned) {
		DialogDisplayData disp;
		disp.address = back_buf;
		sceGxmDisplayQueueAddEntry(gfx->sync[gfx->front_idx], gfx->sync[gfx->back_idx], &disp);
		sceGxmDisplayQueueFinish();
	} else {
		SceDisplayFrameBuf fb;
		memset(&fb, 0, sizeof(fb));
		fb.size        = sizeof(fb);
		fb.base        = back_buf;
		fb.pitch       = DIALOG_FB_STRIDE;
		fb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
		fb.width       = DIALOG_FB_WIDTH;
		fb.height      = DIALOG_FB_HEIGHT;

		sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME);
		sceDisplayWaitVblankStart();
	}

	gfx->front_idx = gfx->back_idx;
	gfx->back_idx  = (gfx->back_idx + DIALOG_FB_STEP) % DIALOG_FB_COUNT;
}

/*
 * Initializes SceMsgDialog, applying a default CommonDialog configuration if
 * the host application has not previously called sceCommonDialogSetConfigParam().
 */
static int open_msg_dialog(const char *message, SceMsgDialogButtonType button_type)
{
	SceMsgDialogUserMessageParam user_param;
	memset(&user_param, 0, sizeof(user_param));
	user_param.buttonType = button_type;
	user_param.msg        = (const SceChar8 *)message;

	SceMsgDialogParam dlg_param;
	sceMsgDialogParamInit(&dlg_param);
	dlg_param.mode         = SCE_MSG_DIALOG_MODE_USER_MSG;
	dlg_param.userMsgParam = &user_param;

	int ret = sceMsgDialogInit(&dlg_param);
	if (ret != (int)SCE_COMMON_DIALOG_ERROR_NOT_CONFIGURED)
		return ret;

	SceCommonDialogConfigParam cfg;
	sceCommonDialogConfigParamInit(&cfg);
	cfg.language          = SCE_SYSTEM_PARAM_LANG_ENGLISH_US;
	cfg.enterButtonAssign = SCE_SYSTEM_PARAM_ENTER_BUTTON_CROSS;
	sceCommonDialogSetConfigParam(&cfg);

	return sceMsgDialogInit(&dlg_param);
}

/*
 * Runs a blocking native SceMsgDialog on stock Vita OS.
 * Guarded strictly by gameosSdkIsGameOS() because SceCommonDialog requires
 * stock-OS PAF/Shell IPC and must never be invoked inside GameOS.
 */
static DialogChoice run_stock_msg_dialog(
	const char *message,
	SceMsgDialogButtonType button_type,
	GameosSdkDialogPresentFn present_cb,
	void *present_userdata)
{
	if (gameosSdkIsGameOS())
		return DIALOG_CHOICE_ERROR;

	DialogGfxCtx gfx;
	int use_own_gfx = (present_cb == NULL);
	if (use_own_gfx && dialog_gfx_init(&gfx) != GAMEOS_SDK_OK)
		return DIALOG_CHOICE_ERROR;

	if (open_msg_dialog(message, button_type) < SCE_RESULT_OK) {
		if (use_own_gfx)
			dialog_gfx_destroy(&gfx);
		return DIALOG_CHOICE_ERROR;
	}

	while (sceMsgDialogGetStatus() != SCE_COMMON_DIALOG_STATUS_FINISHED) {
		if (use_own_gfx)
			dialog_gfx_present_frame(&gfx);
		else
			present_cb(present_userdata);
	}

	SceMsgDialogResult result;
	memset(&result, 0, sizeof(result));
	int got_result = (sceMsgDialogGetResult(&result) == SCE_RESULT_OK);
	sceMsgDialogTerm();

	if (use_own_gfx)
		dialog_gfx_destroy(&gfx);

	if (!got_result)
		return DIALOG_CHOICE_ERROR;

	int accepted =
		(result.result == SCE_COMMON_DIALOG_RESULT_OK) &&
		(button_type == SCE_MSG_DIALOG_BUTTON_TYPE_OK ||
		 result.buttonId == SCE_MSG_DIALOG_BUTTON_ID_YES);

	return accepted ? DIALOG_CHOICE_ACCEPTED : DIALOG_CHOICE_DECLINED;
}

/* ============================================================================
 * Boot orchestration helpers
 * ============================================================================ */

/*
 * Translates a non-ready GameosSdkInstallStatus into its SDK error code and,
 * when dialogs are enabled, presents an explanatory stock-OS SceMsgDialog.
 */
static int report_install_error(
	GameosSdkInstallStatus status,
	int show_dialogs,
	const GameosSdkBootOptions *opt)
{
	const char *notice = NULL;
	int err            = GAMEOS_SDK_ERR_NOT_INSTALLED;

	switch (status) {
	case GAMEOS_SDK_STATUS_NOT_INSTALLED:
		notice =
			"GameOS is not installed.\n\n"
			"Please use the GameOS application to install it before booting.";
		err = GAMEOS_SDK_ERR_NOT_INSTALLED;
		break;

	case GAMEOS_SDK_STATUS_LOADER_OUTDATED:
		notice =
			"The installed GameOS kernel plugin is outdated.\n\n"
			"Please open the GameOS application to update it and restart your system.";
		err = GAMEOS_SDK_ERR_LOADER_OUTDATED;
		break;

	case GAMEOS_SDK_STATUS_LOADER_INACTIVE:
		notice =
			"The GameOS kernel plugin is not active.\n\n"
			"Please use the GameOS application to install it, ensure "
			"ur0:tai/gameos_loader.skprx is listed under *KERNEL in "
			"ur0:tai/config.txt, and restart your system.";
		err = GAMEOS_SDK_ERR_LOADER_INACTIVE;
		break;

	case GAMEOS_SDK_STATUS_BAD_PROFILE:
		err = GAMEOS_SDK_ERR_BAD_PROFILE;
		break;

	case GAMEOS_SDK_STATUS_IN_GAMEOS:
		return GAMEOS_SDK_ALREADY_IN_GAMEOS;

	case GAMEOS_SDK_STATUS_READY:
		return GAMEOS_SDK_OK;
	}

	if (show_dialogs && notice) {
		run_stock_msg_dialog(
			notice,
			SCE_MSG_DIALOG_BUTTON_TYPE_OK,
			opt->present_cb,
			opt->present_userdata);
	}

	return err;
}

/*
 * Resolves the target SELF path from opt->self_path (if supplied) or from the
 * caller's SceAppMgr Title ID (`ux0:app/<TITLEID>/eboot.bin`).
 */
static int resolve_boot_target(
	const GameosSdkBootOptions *opt,
	char *resolved_buf,
	size_t resolved_buf_sz,
	const char **out_target_path)
{
	if (opt->self_path) {
		if (opt->self_path[0] == '\0')
			return GAMEOS_SDK_ERR_INVALID_ARG;
		*out_target_path = opt->self_path;
		return GAMEOS_SDK_OK;
	}

	int ret = resolve_self_eboot_path(resolved_buf, resolved_buf_sz);
	if (ret != GAMEOS_SDK_OK)
		return ret;

	*out_target_path = resolved_buf;
	return GAMEOS_SDK_OK;
}

/*
 * Displays the stock-OS Yes/No reboot confirmation dialog for the target app.
 */
static int confirm_gameos_boot(const GameosSdkBootOptions *opt)
{
	char game_name[TITLE_BUF_MAX];
	resolve_game_name(opt->game_name, game_name, sizeof(game_name));

	char msg[SCE_MSG_DIALOG_USER_MSG_SIZE];
	snprintf(
		msg, sizeof(msg),
		"Boot GameOS?\n\n"
		"The system will restart and run %s in GameOS.\n\n"
		"You can press Power to exit GameOS at any time, or hold Power for 5-10 seconds if it's frozen.",
		game_name);

	DialogChoice choice = run_stock_msg_dialog(
		msg,
		SCE_MSG_DIALOG_BUTTON_TYPE_YESNO,
		opt->present_cb,
		opt->present_userdata);

	if (choice == DIALOG_CHOICE_ACCEPTED)
		return GAMEOS_SDK_OK;
	if (choice == DIALOG_CHOICE_DECLINED)
		return GAMEOS_SDK_ERR_CANCELED;

	return GAMEOS_SDK_ERR_DIALOG_FAILED;
}

/*
 * Persists target_path into ur0:gameos/boot.cfg and triggers the warm-reset
 * handoff via gameos_loader.skprx.
 */
static int dispatch_kernel_boot(
	const GameosSdkProfileInfo *info,
	const char *target_path)
{
	int ret = write_boot_cfg(target_path);
	if (ret != GAMEOS_SDK_OK)
		return ret;

	GameosLoaderBootReq req;
	memset(&req, 0, sizeof(req));
	req.size = (uint32_t)sizeof(req);
	req.mode = BOOT_MODE_DEFAULT;
	snprintf(req.nsbl_path,   sizeof(req.nsbl_path),   "%s", info->nsbl_path);
	snprintf(req.bundle_path, sizeof(req.bundle_path), "%s", info->bundle_path);

	if (gameosLoaderBoot(&req) < SCE_RESULT_OK)
		return GAMEOS_SDK_ERR_BOOT_FAILED;

	return GAMEOS_SDK_OK;
}

/* ============================================================================
 * Public API
 * ============================================================================ */

uint32_t gameosSdkGetRuntimeVersion(void)
{
	if (!is_syscall_stub_linked((uintptr_t)gameosRuntimeGetVersion))
		return 0u;

	return gameosRuntimeGetVersion();
}

int gameosSdkIsGameOS(void)
{
	/* 1. Primary signal: GameosRuntime syscall exported only by gameos_stubs.skprx */
	if (gameosSdkGetRuntimeVersion() != 0u)
		return 1;

	/* 2. Negative signal: GameosLoader syscall exists only under stock Enso */
	if (is_syscall_stub_linked((uintptr_t)gameosLoaderGetStatus))
		return 0;

	/* 3. Fallback: free user-main RAM exceeding the stock extended-memory ceiling */
	SceKernelFreeMemorySizeInfo info;
	memset(&info, 0, sizeof(info));
	info.size = (int)sizeof(info);

	if (sceKernelGetFreeMemorySize(&info) == SCE_RESULT_OK &&
	    info.size_user > 0 &&
	    (uint32_t)info.size_user >= FALLBACK_GAMEOS_MAIN_BYTES)
		return 1;

	return 0;
}

int gameosSdkIsRunningInGameOS(void)
{
	return gameosSdkIsGameOS();
}

int gameosSdkIsLoaderActive(uint32_t *out_version)
{
	if (!is_syscall_stub_linked((uintptr_t)gameosLoaderGetStatus))
		return 0;

	uint32_t version = 0u;
	if (gameosLoaderGetStatus(&version) < SCE_RESULT_OK)
		return 0;

	if (out_version)
		*out_version = version;

	return 1;
}

int gameosSdkGetProfileInfo(GameosProfile profile, GameosSdkProfileInfo *out)
{
	if (!out)
		return GAMEOS_SDK_ERR_INVALID_ARG;
	if ((unsigned)profile >= (unsigned)GAMEOS_PROFILE_COUNT)
		return GAMEOS_SDK_ERR_BAD_PROFILE;

	*out = s_profiles[profile];
	return GAMEOS_SDK_OK;
}

int gameosSdkIsProfileInstalled(GameosProfile profile)
{
	GameosSdkProfileInfo info;
	if (gameosSdkGetProfileInfo(profile, &info) != GAMEOS_SDK_OK)
		return 0;

	if (is_syscall_stub_linked((uintptr_t)gameosLoaderCheckProfile))
		return (gameosLoaderCheckProfile((uint32_t)profile) == LOADER_PROFILE_INSTALLED) ? 1 : 0;

	return check_profile_files_user(&info, NULL);
}

int gameosSdkIsInstalled(void)
{
	return gameosSdkIsProfileInstalled(GAMEOS_PROFILE_DEFAULT);
}

GameosSdkInstallStatus gameosSdkCheckInstallStatus(GameosProfile profile)
{
	if (gameosSdkIsGameOS())
		return GAMEOS_SDK_STATUS_IN_GAMEOS;

	GameosSdkProfileInfo info;
	if (gameosSdkGetProfileInfo(profile, &info) != GAMEOS_SDK_OK)
		return GAMEOS_SDK_STATUS_BAD_PROFILE;

	/* Kernel-delegated check works uniformly for both SAFE and UNSAFE callers */
	if (is_syscall_stub_linked((uintptr_t)gameosLoaderCheckProfile)) {
		if (gameosLoaderCheckProfile((uint32_t)profile) != LOADER_PROFILE_INSTALLED)
			return GAMEOS_SDK_STATUS_NOT_INSTALLED;

		if (!gameosSdkIsLoaderActive(NULL))
			return GAMEOS_SDK_STATUS_LOADER_INACTIVE;

		return GAMEOS_SDK_STATUS_READY;
	}

	int eacces = 0;
	if (check_profile_files_user(&info, &eacces)) {
		return gameosSdkIsLoaderActive(NULL)
			? GAMEOS_SDK_STATUS_READY
			: GAMEOS_SDK_STATUS_LOADER_INACTIVE;
	}

	/* SAFE process hitting EACCES against an older v1.0 gameos_loader.skprx */
	if (eacces && gameosSdkIsLoaderActive(NULL))
		return GAMEOS_SDK_STATUS_LOADER_OUTDATED;

	return GAMEOS_SDK_STATUS_NOT_INSTALLED;
}

int gameosSdkBootEx(const GameosSdkBootOptions *opt)
{
	if (gameosSdkIsGameOS())
		return GAMEOS_SDK_ALREADY_IN_GAMEOS;

	if (!opt || opt->size != (uint32_t)sizeof(*opt))
		return GAMEOS_SDK_ERR_INVALID_ARG;

	GameosSdkProfileInfo info;
	int ret = gameosSdkGetProfileInfo(opt->profile, &info);
	if (ret != GAMEOS_SDK_OK)
		return ret;

	int show_dialogs = ((opt->flags & GAMEOS_SDK_BOOT_FLAG_NO_DIALOG) == 0u);

	GameosSdkInstallStatus status = gameosSdkCheckInstallStatus(opt->profile);
	if (status != GAMEOS_SDK_STATUS_READY)
		return report_install_error(status, show_dialogs, opt);

	char resolved_path[SELF_PATH_MAX];
	const char *target_path = NULL;
	ret = resolve_boot_target(opt, resolved_path, sizeof(resolved_path), &target_path);
	if (ret != GAMEOS_SDK_OK)
		return ret;

	if (show_dialogs) {
		ret = confirm_gameos_boot(opt);
		if (ret != GAMEOS_SDK_OK)
			return ret;
	}

	return dispatch_kernel_boot(&info, target_path);
}

int gameosSdkBootPath(const char *self_path, GameosProfile profile)
{
	if (!self_path || self_path[0] == '\0')
		return GAMEOS_SDK_ERR_INVALID_ARG;

	GameosSdkBootOptions opt;
	gameosSdkBootOptionsInit(&opt, profile);
	opt.self_path = self_path;
	return gameosSdkBootEx(&opt);
}

int gameosSdkBootSelf(GameosProfile profile)
{
	GameosSdkBootOptions opt;
	gameosSdkBootOptionsInit(&opt, profile);
	return gameosSdkBootEx(&opt);
}
