// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * GameOS Manager PAF user interface
 *
 * Copyright (C) 2026 shoui520
 */

#include <limits>
#include <stdint.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <paf.h>
#include <paf/widget/w_dialog.h>

#include "app_scanner.h"
#include "payload_sync.h"
#include "savestate_mgr.h"

using namespace paf;
using namespace paf::ui;

/* 3.65-CEX weak imports: ScePafWidget + SceCommonGuiDialog (0x4B4AAE97) */
extern "C" {

void    pafWidgetSetFocus(Widget *w, const void *focus_info);
int32_t pafWidgetSetModal(Widget *w, int32_t mode, int32_t option);
int32_t pafWidgetSetDestroyTimer(Widget *w, float time_ms);

typedef void (*CommonGuiDialogFunction)(int32_t dialogId, int32_t button, void *arg);

struct CommonGuiDialogButton {
	int32_t  index;
	uint32_t labelId;
	int32_t  button;
	uint32_t styleId;
};

struct CommonGuiDialogPage {
	uint32_t id[3];
};

struct CommonGuiDialogLayout {
	const CommonGuiDialogPage   *page;
	const PartsList             *parts;
	const CommonGuiDialogButton *buttons;
};

int32_t SceCommonGuiDialog_6CE14F66(
	Plugin *plugin,
	const paf::wstring &heading,
	const paf::wstring &text,
	const CommonGuiDialogLayout *layout,
	CommonGuiDialogFunction func,
	void *arg);
void SceCommonGuiDialog_BC311DC0(int32_t dialogId);

} /* extern "C" */

enum {
	UI_OK           =  0,
	UI_ERR_NO_MEM   = -1,
	INVALID_DIALOG  = -1,
	INVALID_UID     = -1,
	INVALID_APP_IDX = -1,
};

enum {
	CGD_BTN_OK     = 2,
	CGD_BTN_CANCEL = 3,
	CGD_BTN_YES    = 4,
	CGD_BTN_NO     = 5,
};

/* 3.65-CEX common_resource.rco hashes for SceCommonGuiDialog */
enum {
	CGD_PAGE_MSG_ROOT   = 0x3A918C2Cu,
	CGD_PAGE_WAIT_ROOT  = 0xFE5EC831u,
	CGD_PAGE_COMMON_MID = 0x438C7285u,
	CGD_PAGE_OK_LEAF    = 0xD3AA1490u,
	CGD_PAGE_NOYES_LEAF = 0x72F4CDB2u,
	CGD_PAGE_WAIT_LEAF  = 0x0C7FA69Cu,

	CGD_PART_TEXT_ID    = 1,
	CGD_PART_BTN_L_ID   = 12,
	CGD_PART_BTN_R_ID   = 13,
	CGD_PART_TEXT_HASH  = 0xD0791765u,
	CGD_PART_BTN_L_HASH = 0x5049F5E4u,
	CGD_PART_BTN_R_HASH = 0xBD559A97u,

	CGD_LBL_OK          = 0x805BECA6u,
	CGD_LBL_NO          = 0xA060AED9u,
	CGD_LBL_YES         = 0x18A9DA04u,
	CGD_STYLE_PRIMARY   = 0x20413274u,
	CGD_STYLE_SECONDARY = 0xC17D7980u,

	/* 3.65-CEX common_resource.rco hashes for native PopupListView STYLE1 (Settings sheet) */
	POPUP_RCO_TMPL_STYLE1 = 0x84C1CAF8u,
	POPUP_RCO_PANEL       = 0xABF2353Au,
	POPUP_RCO_LIST_VIEW   = 0xD41F9959u,

	POPUP_EVENT_BACK      = 0x00020019,
	PAF_MODAL_CAPTURE     = 0,
	PAF_MODAL_OPT_SHEET   = 1,
	PAF_MODAL_OFF         = 2,
	PAF_COMMON_SE_CANCEL  = 2,
};

enum {
	MAX_NAV_DEPTH         = 4,
	PRIO_BG               = 200,
	PRIO_PAGE_BASE        = 150,
	PRIO_PAGE_STEP        = 10,
	PRIO_POPUP            = 16,
	PRIO_DEV_NOTICE       = 6,

	META_UPDATES_PER_FRAME = 8,
	ICONS_PER_FRAME        = 4,
	ICON_CACHE_MAX         = 24,

	SCREEN_W              = 960,
	SCREEN_H              = 544,
	LIST_CELL_W           = 840,
	LIST_CELL_H           = 80,
	POPUP_PANEL_W         = 500,
	POPUP_PANEL_H         = 600,
	POPUP_CELL_H          = 70,

	SURF_POOL_SZ          = 8 * 1024 * 1024,
	TEXT_POOL_SZ          = 1 * 1024 * 1024,
	FW_GFX_OPT            = 7,

	WORKER_STACK_SZ       = 0x10000,
	MANAGE_THR_PRIO       = 0x10000102,
	APP_LAZY_THR_PRIO     = 0x10000105,

	SLIDE_GUARD_US        = 460 * 1000,
	POPUP_GUARD_US        = 260 * 1000,
	OFFSCREEN_META_YIELD_US = 5 * 1000,
	WORKER_IDLE_US        = 40 * 1000,
};

static const float PAGE_ROOT_FADE_MS  = 220.0f;
static const float DEV_NOTICE_FONT_PT = 20.0f;
static const float DEV_NOTICE_POS_X   = -465.0f;
static const float DEV_NOTICE_POS_Y   = -252.0f;

enum PageKind {
	PAGE_ROOT       = 0,
	PAGE_MANAGE     = 1,
	PAGE_START      = 2,
	PAGE_APPS       = 3,
	PAGE_SAVESTATES = 4,
};

enum RowValueKind {
	ROW_VAL_NONE       = 0,
	ROW_VAL_MANAGE     = 1,
	ROW_VAL_PROFILE    = 2,
	ROW_VAL_SAVESTATES = 3,
};

enum PendingAction {
	ACT_NONE = 0,
	ACT_DO_DELETE,
	ACT_OPEN_SELECT_APP,
	ACT_LAUNCH_SELECTED_APP,
	ACT_LOAD_SELECTED_STATE,
};

enum WorkerKind {
	WORK_NONE = 0,
	WORK_INSTALL,
	WORK_DELETE,
	WORK_LOAD_STATE,
};

enum MetaState {
	META_PENDING = 0,
	META_LOADING = 1,
	META_READY   = 2,
	META_APPLIED = 3,
};

enum IconState {
	ICON_NONE     = -1,
	ICON_PENDING  =  0,
	ICON_READY    =  1,
	ICON_ATTACHED =  2,
	ICON_EVICTED  =  3,
};

struct PageSlot {
	PageKind    kind;
	const char *page_id;
	Scene      *scene;
	Widget     *first_btn;
	Widget     *last_focused_btn;
};

static Framework *g_fw           = NULL;
static Plugin    *g_plugin       = NULL;
static Scene     *g_bg_scene     = NULL;
static Scene     *g_notice_scene = NULL;

static PageSlot  g_stack[MAX_NAV_DEPTH];
static int       g_stack_depth         = 0;
static SceUInt64 g_transition_until_us = 0;

static Text         *g_root_manage_val     = NULL;
static Text         *g_start_profile_val   = NULL;
static Text         *g_start_savestate_val = NULL;
static GameosProfile g_selected_profile    = GAMEOS_PROFILE_DEFAULT;

static GameosSaveStateItem            g_savestates[GAMEOS_MAX_SAVESTATES];
static int                            g_savestate_count  = 0;
static int                            g_selected_ss_idx  = INVALID_APP_IDX;
static intrusive_ptr<graph::Surface> *g_ss_surfaces      = NULL;
static char                           g_load_err[192];
static int                            g_load_requested   = 0;

static int      g_popup_open        = 0;
static uint32_t g_popup_seq         = 0;
static char     g_popup_page_id[32];
static Scene   *g_popup_scene       = NULL;
static Widget  *g_popup_panel       = NULL;
static Widget  *g_popup_dim         = NULL;
static Widget  *g_popup_initial_btn = NULL;

static GameosAppEntry                g_apps[GAMEOS_MAX_APPS];
static volatile int                  g_app_count           = 0;
static volatile int                  g_enum_done           = 0;
static int                           g_apps_cells_inserted = 0;
static ListView                     *g_apps_list_view      = NULL;
static int                           g_selected_app_idx    = INVALID_APP_IDX;

static intrusive_ptr<graph::Surface> *g_app_surfaces = NULL;
static volatile int                   g_app_cell_live[GAMEOS_MAX_APPS];
static volatile int                   g_app_meta_state[GAMEOS_MAX_APPS];
static volatile int                   g_app_icon_state[GAMEOS_MAX_APPS];
static uint32_t                       g_app_icon_lru[GAMEOS_MAX_APPS];
static Text                          *g_app_title_texts[GAMEOS_MAX_APPS];
static Plane                         *g_app_icon_planes[GAMEOS_MAX_APPS];
static volatile int                   g_cached_icon_count  = 0;
static uint32_t                       g_lru_clock          = 0;
static int                            g_app_worker_started = 0;
static volatile int                   g_app_worker_stop    = 0;
static SceUID                         g_app_worker_thread  = INVALID_UID;

static int32_t                g_active_dialog_id  = INVALID_DIALOG;
static int32_t                g_waiting_dialog_id = INVALID_DIALOG;
static volatile PendingAction g_deferred_action   = ACT_NONE;
static volatile int           g_reactivate_top    = 0;

static volatile WorkerKind g_worker_kind = WORK_NONE;
static volatile int        g_worker_done = 0;
static int                 g_worker_ret  = 0;
static GameosInstallResult g_install_res;
static char                g_delete_err[192];

static int g_boot_requested = 0;

/* UTF-8 -> UTF-16 (-fshort-wchar) conversion */
static paf::wstring utf8_to_ws(const char *s)
{
	if (!s || !*s)
		return paf::wstring();

	wchar_t tmp[512];
	size_t len = 0;
	const unsigned char *p = (const unsigned char *)s;

	while (*p && len + 2 < sizeof(tmp) / sizeof(tmp[0])) {
		uint32_t cp = 0;

		if (*p < 0x80u) {
			cp = *p++;
		} else if ((*p & 0xE0u) == 0xC0u && p[1]) {
			cp = ((uint32_t)(p[0] & 0x1Fu) << 6) | (uint32_t)(p[1] & 0x3Fu);
			p += 2;
		} else if ((*p & 0xF0u) == 0xE0u && p[1] && p[2]) {
			cp = ((uint32_t)(p[0] & 0x0Fu) << 12) |
			     ((uint32_t)(p[1] & 0x3Fu) << 6)  |
			      (uint32_t)(p[2] & 0x3Fu);
			p += 3;
		} else if ((*p & 0xF8u) == 0xF0u && p[1] && p[2] && p[3]) {
			cp = ((uint32_t)(p[0] & 0x07u) << 18) |
			     ((uint32_t)(p[1] & 0x3Fu) << 12) |
			     ((uint32_t)(p[2] & 0x3Fu) << 6)  |
			      (uint32_t)(p[3] & 0x3Fu);
			p += 4;
		} else {
			p++;
			continue;
		}

		if (cp <= 0xFFFFu) {
			tmp[len++] = (wchar_t)cp;
		} else if (cp <= 0x10FFFFu) {
			cp -= 0x10000u;
			tmp[len++] = (wchar_t)(0xD800u + (cp >> 10));
			tmp[len++] = (wchar_t)(0xDC00u + (cp & 0x3FFu));
		}
	}

	tmp[len] = L'\0';
	return paf::wstring(tmp);
}

/* scene stack, transition guard, and dialog helpers */

static int dialog_is_open(void)
{
	return g_active_dialog_id >= 0 || g_waiting_dialog_id >= 0;
}

static int transition_is_busy(void)
{
	return sceKernelGetProcessTimeWide() < g_transition_until_us;
}

static int input_is_locked(void)
{
	return dialog_is_open() || g_popup_open || transition_is_busy();
}

static void arm_transition_guard(void)
{
	g_transition_until_us = sceKernelGetProcessTimeWide() + (SceUInt64)SLIDE_GUARD_US;
}

static void record_top_focus(Handler *self)
{
	if (g_stack_depth > 0)
		g_stack[g_stack_depth - 1].last_focused_btn = (Widget *)self;
}

static Scene *top_scene(void)
{
	if (g_stack_depth <= 0)
		return NULL;
	return g_stack[g_stack_depth - 1].scene;
}

static void deactivate_top_scene(void)
{
	Scene *sc = top_scene();
	if (sc)
		sc->SetActivate(false);
}

static void activate_top_scene(void)
{
	if (g_stack_depth <= 0)
		return;

	PageSlot &slot = g_stack[g_stack_depth - 1];
	if (slot.scene)
		slot.scene->SetActivate(true);

	Widget *focus_w = slot.last_focused_btn ? slot.last_focused_btn : slot.first_btn;
	if (focus_w)
		pafWidgetSetFocus(focus_w, NULL);
}

/* SceCommonGuiDialog wrappers */

static Plugin *get_common_resource_plugin(void)
{
	Plugin *cr = Plugin::Find("__system__common_resource");
	return cr ? cr : g_plugin;
}

static void on_common_dialog_button(int32_t dialogId, int32_t button, void *arg)
{
	PendingAction yes_act = (PendingAction)(intptr_t)arg;

	SceCommonGuiDialog_BC311DC0(dialogId);
	if (g_active_dialog_id == dialogId)
		g_active_dialog_id = INVALID_DIALOG;

	if (button == CGD_BTN_YES && yes_act != ACT_NONE)
		g_deferred_action = yes_act;
	else
		g_reactivate_top = 1;
}

static void show_ok_dialog(const paf::wstring &msg)
{
	static const CommonGuiDialogPage kPageOk = {
		{ CGD_PAGE_MSG_ROOT, CGD_PAGE_COMMON_MID, CGD_PAGE_OK_LEAF }
	};
	static const CommonGuiDialogButton kButtonsOk[] = {
		{ CGD_PART_BTN_L_ID, CGD_LBL_OK, CGD_BTN_OK, CGD_STYLE_PRIMARY },
		{ 0, 0, 0, 0 },
	};

	PartsList parts[3];
	parts[0].parts_id = CGD_PART_TEXT_ID;
	parts[0].id       = IDParam((uint32_t)CGD_PART_TEXT_HASH);
	parts[1].parts_id = CGD_PART_BTN_L_ID;
	parts[1].id       = IDParam((uint32_t)CGD_PART_BTN_L_HASH);
	parts[2].parts_id = 0;
	parts[2].id       = IDParam();

	CommonGuiDialogLayout layout = { &kPageOk, parts, kButtonsOk };

	deactivate_top_scene();
	g_active_dialog_id = SceCommonGuiDialog_6CE14F66(
		get_common_resource_plugin(),
		paf::wstring(),
		msg,
		&layout,
		on_common_dialog_button,
		(void *)(intptr_t)ACT_NONE);
}

static void show_yesno_dialog(const paf::wstring &msg, PendingAction on_yes)
{
	static const CommonGuiDialogPage kPageNoYes = {
		{ CGD_PAGE_MSG_ROOT, CGD_PAGE_COMMON_MID, CGD_PAGE_NOYES_LEAF }
	};
	static const CommonGuiDialogButton kButtonsNoYes[] = {
		{ CGD_PART_BTN_L_ID, CGD_LBL_NO,  CGD_BTN_NO,  CGD_STYLE_SECONDARY },
		{ CGD_PART_BTN_R_ID, CGD_LBL_YES, CGD_BTN_YES, CGD_STYLE_PRIMARY   },
		{ 0, 0, 0, 0 },
	};

	PartsList parts[4];
	parts[0].parts_id = CGD_PART_TEXT_ID;
	parts[0].id       = IDParam((uint32_t)CGD_PART_TEXT_HASH);
	parts[1].parts_id = CGD_PART_BTN_L_ID;
	parts[1].id       = IDParam((uint32_t)CGD_PART_BTN_L_HASH);
	parts[2].parts_id = CGD_PART_BTN_R_ID;
	parts[2].id       = IDParam((uint32_t)CGD_PART_BTN_R_HASH);
	parts[3].parts_id = 0;
	parts[3].id       = IDParam();

	CommonGuiDialogLayout layout = { &kPageNoYes, parts, kButtonsNoYes };

	deactivate_top_scene();
	g_active_dialog_id = SceCommonGuiDialog_6CE14F66(
		get_common_resource_plugin(),
		paf::wstring(),
		msg,
		&layout,
		on_common_dialog_button,
		(void *)(intptr_t)on_yes);
}

static void show_waiting_dialog(const paf::wstring &msg)
{
	static const CommonGuiDialogPage kPageWait = {
		{ CGD_PAGE_WAIT_ROOT, CGD_PAGE_COMMON_MID, CGD_PAGE_WAIT_LEAF }
	};
	static const CommonGuiDialogButton kButtonsNone[] = {
		{ 0, 0, 0, 0 },
	};

	PartsList parts[2];
	parts[0].parts_id = CGD_PART_TEXT_ID;
	parts[0].id       = IDParam((uint32_t)CGD_PART_TEXT_HASH);
	parts[1].parts_id = 0;
	parts[1].id       = IDParam();

	CommonGuiDialogLayout layout = { &kPageWait, parts, kButtonsNone };

	deactivate_top_scene();
	g_waiting_dialog_id = SceCommonGuiDialog_6CE14F66(
		get_common_resource_plugin(),
		paf::wstring(),
		msg,
		&layout,
		NULL,
		NULL);
}

static void close_waiting_dialog(void)
{
	if (g_waiting_dialog_id < 0)
		return;

	SceCommonGuiDialog_BC311DC0(g_waiting_dialog_id);
	g_waiting_dialog_id = INVALID_DIALOG;
}

/* non-blocking lazy app scanner and visibility-prioritized icon decoder */

static void decode_one_icon(int idx)
{
	if (g_apps[idx].icon_path[0] == '\0') {
		g_app_icon_state[idx] = ICON_NONE;
		return;
	}

	LocalFile *lf = new LocalFile();
	if (!lf) {
		g_app_icon_state[idx] = ICON_NONE;
		return;
	}

	LocalFile::OpenArg oarg;
	oarg.filename = g_apps[idx].icon_path;
	oarg.flag     = SCE_O_RDONLY;
	oarg.mode     = 0;

	if (lf->Open(&oarg) < 0) {
		delete lf;
		g_app_icon_state[idx] = ICON_NONE;
		return;
	}

	paf::common::SharedPtr<File> base_file(lf);
	graph::SurfacePool *pool = graph::SurfacePool::GetPool(0);
	intrusive_ptr<graph::Surface> surf = graph::Surface::Load(pool, base_file, NULL);

	if (surf.get()) {
		g_app_surfaces[idx] = surf;
		__sync_add_and_fetch(&g_cached_icon_count, 1);
		__sync_synchronize();
		g_app_icon_state[idx] = ICON_READY;
	} else {
		g_app_icon_state[idx] = ICON_NONE;
	}
}

static int find_visible_pending_meta(int count)
{
	for (int i = 0; i < count; i++) {
		if (g_app_cell_live[i] && g_app_meta_state[i] == META_PENDING)
			return i;
	}
	return INVALID_APP_IDX;
}

static int find_visible_pending_icon(int count)
{
	for (int i = 0; i < count; i++) {
		if (!g_app_cell_live[i])
			continue;
		if (g_app_meta_state[i] < META_READY)
			continue;
		if (g_app_icon_state[i] == ICON_PENDING || g_app_icon_state[i] == ICON_EVICTED)
			return i;
	}
	return INVALID_APP_IDX;
}

static int find_any_pending_meta(int count, int start_cursor)
{
	int idx = start_cursor;
	for (int off = 0; off < count; off++) {
		if (idx >= count)
			idx = 0;
		if (g_app_meta_state[idx] == META_PENDING)
			return idx;
		idx++;
	}
	return INVALID_APP_IDX;
}

static int app_lazy_worker_thread(SceSize args, void *argp)
{
	(void)args;
	(void)argp;

	/* fast directory-only pass (< 5 ms for 200+ titles) */
	int count = gameos_enumerate_app_dirs(g_apps, GAMEOS_MAX_APPS);
	for (int i = 0; i < count; i++) {
		g_app_meta_state[i] = META_PENDING;
		g_app_icon_state[i] = ICON_PENDING;
	}

	g_app_count = count;
	__sync_synchronize();
	g_enum_done = 1;

	int bg_cursor = 0;

	while (!g_app_worker_stop) {
		if (count <= 0) {
			sceKernelDelayThread(WORKER_IDLE_US);
			continue;
		}

		/* Priority 1: resolve param.sfo for currently visible rows first */
		int idx = find_visible_pending_meta(count);
		if (idx >= 0) {
			if (__sync_bool_compare_and_swap(&g_app_meta_state[idx], META_PENDING, META_LOADING)) {
				gameos_resolve_app_meta(&g_apps[idx]);
				__sync_synchronize();
				g_app_meta_state[idx] = META_READY;
			}
			continue;
		}

		/* Priority 2: decode PNG icon for currently visible rows (respecting LRU cap) */
		if (g_cached_icon_count < ICON_CACHE_MAX) {
			idx = find_visible_pending_icon(count);
			if (idx >= 0) {
				decode_one_icon(idx);
				continue;
			}
		}

		/* Priority 3: gently resolve offscreen param.sfo titles (no offscreen PNG decode) */
		idx = find_any_pending_meta(count, bg_cursor);
		if (idx >= 0) {
			bg_cursor = idx + 1;
			if (bg_cursor >= count)
				bg_cursor = 0;
			if (__sync_bool_compare_and_swap(&g_app_meta_state[idx], META_PENDING, META_LOADING)) {
				gameos_resolve_app_meta(&g_apps[idx]);
				__sync_synchronize();
				g_app_meta_state[idx] = META_READY;
			}
			sceKernelDelayThread(OFFSCREEN_META_YIELD_US);
			continue;
		}

		sceKernelDelayThread(WORKER_IDLE_US);
	}

	return 0;
}

static void start_app_lazy_worker(void)
{
	if (!g_app_surfaces)
		g_app_surfaces = new intrusive_ptr<graph::Surface>[GAMEOS_MAX_APPS];

	if (g_app_worker_started)
		return;

	g_app_worker_started = 1;
	g_app_worker_stop    = 0;
	g_app_worker_thread  = sceKernelCreateThread(
		"GameOSAppLazy", app_lazy_worker_thread, APP_LAZY_THR_PRIO, WORKER_STACK_SZ, 0, 0, NULL);
	if (g_app_worker_thread >= 0)
		sceKernelStartThread(g_app_worker_thread, 0, NULL);
}

/* background install / delete worker */

static int manage_worker_thread(SceSize args, void *argp)
{
	(void)args;
	(void)argp;

	if (g_worker_kind == WORK_INSTALL) {
		g_worker_ret = gameos_install(&g_install_res);
	} else if (g_worker_kind == WORK_DELETE) {
		g_delete_err[0] = '\0';
		g_worker_ret    = gameos_delete(g_delete_err, sizeof(g_delete_err));
	} else if (g_worker_kind == WORK_LOAD_STATE) {
		g_load_err[0] = '\0';
		if (g_selected_ss_idx >= 0 && g_selected_ss_idx < g_savestate_count)
			g_worker_ret = gameos_restore_savestate_savedata(
				&g_savestates[g_selected_ss_idx], g_load_err, sizeof(g_load_err));
		else
			g_worker_ret = -1;
	}

	g_worker_done = 1;
	return 0;
}

static void start_manage_worker(WorkerKind kind)
{
	if (g_worker_kind != WORK_NONE)
		return;

	g_worker_kind = kind;
	g_worker_done = 0;
	g_worker_ret  = 0;

	show_waiting_dialog(
		(kind == WORK_LOAD_STATE) ? L"Restoring savedata..." : L"Please wait...");

	SceUID tid = sceKernelCreateThread(
		"GameOSManage", manage_worker_thread, MANAGE_THR_PRIO, WORKER_STACK_SZ, 0, 0, NULL);
	if (tid >= 0)
		sceKernelStartThread(tid, 0, NULL);
	else
		manage_worker_thread(0, NULL);
}

static void push_page(PageKind kind);
static void pop_page(void);
static void refresh_root_status(void);
static void refresh_profile_value(void);
static void refresh_savestate_value(void);
static void open_profile_popup(void);
static void close_profile_popup(void);

static void request_boot_self(const char *self_path)
{
	char err[256];
	err[0] = '\0';

	if (gameos_prepare_boot(self_path, g_selected_profile, err, sizeof(err)) < 0) {
		show_ok_dialog(utf8_to_ws(err));
		return;
	}

	/* shut down PAF before issuing kernel reboot */
	g_app_worker_stop = 1;
	g_boot_requested  = 1;
	g_fw->RequestShutdown();
}

/* button callbacks */

static void on_back_clicked(int32_t type, Handler *self, Event *e, void *userdata)
{
	(void)type; (void)self; (void)e; (void)userdata;
	if (input_is_locked())
		return;

	pop_page();
}

static void on_root_manage_clicked(int32_t type, Handler *self, Event *e, void *userdata)
{
	(void)type; (void)e; (void)userdata;
	if (input_is_locked())
		return;

	record_top_focus(self);
	push_page(PAGE_MANAGE);
}

static void on_root_start_clicked(int32_t type, Handler *self, Event *e, void *userdata)
{
	(void)type; (void)e; (void)userdata;
	if (input_is_locked())
		return;

	record_top_focus(self);
	push_page(PAGE_START);
}

static void on_manage_install_clicked(int32_t type, Handler *self, Event *e, void *userdata)
{
	(void)type; (void)e; (void)userdata;
	if (input_is_locked())
		return;

	record_top_focus(self);
	start_manage_worker(WORK_INSTALL);
}

static void on_manage_delete_clicked(int32_t type, Handler *self, Event *e, void *userdata)
{
	(void)type; (void)e; (void)userdata;
	if (input_is_locked())
		return;

	record_top_focus(self);

	if (!gameos_is_installed()) {
		show_ok_dialog(L"GameOS is not installed.");
		return;
	}

	show_yesno_dialog(L"Do you want to delete GameOS?", ACT_DO_DELETE);
}

static void on_start_profile_clicked(int32_t type, Handler *self, Event *e, void *userdata)
{
	(void)type; (void)e; (void)userdata;
	if (input_is_locked())
		return;

	record_top_focus(self);
	open_profile_popup();
}

static void on_start_savestates_clicked(int32_t type, Handler *self, Event *e, void *userdata)
{
	(void)type; (void)e; (void)userdata;
	if (input_is_locked())
		return;

	record_top_focus(self);
	g_savestate_count = gameos_scan_savestates(g_savestates, GAMEOS_MAX_SAVESTATES);
	refresh_savestate_value();

	if (g_savestate_count <= 0) {
		show_ok_dialog(
			L"No save states found.\n\n"
			L"Press the PS button inside GameOS to save a state.");
		return;
	}

	push_page(PAGE_SAVESTATES);
}

static const char *fw_label_from_u32(uint32_t fw)
{
	uint32_t mm = fw & 0xFFFF0000u;
	if (mm == (GAMEOS_FW_360 & 0xFFFF0000u))
		return "3.60";
	if (mm == (GAMEOS_FW_365 & 0xFFFF0000u))
		return "3.65";
	return "Unknown";
}

static void on_savestate_item_clicked(int32_t type, Handler *self, Event *e, void *userdata)
{
	(void)type; (void)e;
	if (input_is_locked())
		return;

	int idx = (int)(intptr_t)userdata;
	if (idx < 0 || idx >= g_savestate_count)
		return;

	record_top_focus(self);

	GameosLoaderStatus lst;
	gameos_query_loader_status(&lst);
	if (!lst.stub_linked) {
		show_ok_dialog(
			L"The GameOS kernel plugin is not active.\n\n"
			L"Add ur0:tai/gameos_loader.skprx under *KERNEL in ur0:tai/config.txt and restart your system.");
		return;
	}
	if (lst.loader_version < 0x00010300u) {
		show_ok_dialog(
			L"The active gameos_loader.skprx does not support Load Save State.\n\n"
			L"Reinstall GameOS from [Manage GameOS] and restart your system.");
		return;
	}

	const GameosSaveStateItem &it = g_savestates[idx];

	GameosFwInfo fw;
	gameos_detect_real_fw(&fw);
	if (!fw.supported || (fw.raw_fw & 0xFFFF0000u) != (it.meta.fw_version & 0xFFFF0000u)) {
		char msg[192];
		sce_paf_snprintf(
			msg, sizeof(msg),
			"This save state was created on %s and cannot be loaded on %s.",
			fw_label_from_u32(it.meta.fw_version),
			fw.fw_tag[0] ? fw.fw_tag : "this firmware");
		show_ok_dialog(utf8_to_ws(msg));
		return;
	}

	g_selected_ss_idx = idx;

	uint32_t mb10 = (uint32_t)(((uint64_t)it.meta.state_bytes * 10u) >> 20);
	char info[256];
	sce_paf_snprintf(
		info, sizeof(info),
		"Load %s (Slot %u)?\n\n"
		"Saved: %04u-%02u-%02u %02u:%02u | %u.%u MB\n"
		"Firmware: %s\n\n"
		"The system will restart and resume this state.",
		it.meta.title_name,
		(unsigned)it.meta.slot,
		(unsigned)it.meta.year, (unsigned)it.meta.month, (unsigned)it.meta.day,
		(unsigned)it.meta.hour, (unsigned)it.meta.minute,
		(unsigned)(mb10 / 10u), (unsigned)(mb10 % 10u),
		fw_label_from_u32(it.meta.fw_version));

	show_yesno_dialog(utf8_to_ws(info), ACT_LOAD_SELECTED_STATE);
}

static void on_start_memtest_clicked(int32_t type, Handler *self, Event *e, void *userdata)
{
	(void)type; (void)e; (void)userdata;
	if (input_is_locked())
		return;

	record_top_focus(self);
	request_boot_self(GAMEOS_MEMTEST_SELF_PATH);
}

static void on_start_select_app_clicked(int32_t type, Handler *self, Event *e, void *userdata)
{
	(void)type; (void)e; (void)userdata;
	if (input_is_locked())
		return;

	record_top_focus(self);
	show_yesno_dialog(
		L"Applications that were not developed for GameOS will not benefit from it and may not work properly.\n\n"
		L"Do you want to continue?",
		ACT_OPEN_SELECT_APP);
}

static void on_app_item_clicked(int32_t type, Handler *self, Event *e, void *userdata)
{
	(void)type; (void)e;
	if (input_is_locked())
		return;

	int idx = (int)(intptr_t)userdata;
	if (idx < 0 || idx >= g_app_count)
		return;

	record_top_focus(self);

	if (__sync_bool_compare_and_swap(&g_app_meta_state[idx], META_PENDING, META_LOADING)) {
		gameos_resolve_app_meta(&g_apps[idx]);
		__sync_synchronize();
		g_app_meta_state[idx] = META_READY;
	} else {
		while (g_app_meta_state[idx] == META_LOADING)
			sceKernelDelayThread(OFFSCREEN_META_YIELD_US);
	}

	if (!g_apps[idx].is_valid) {
		show_ok_dialog(L"This application is not a native PS Vita application.");
		return;
	}

	if (!gameos_is_profile_installed(g_selected_profile)) {
		show_ok_dialog(L"GameOS is not installed for this profile.\n\nInstall GameOS from [Manage GameOS] first.");
		return;
	}

	GameosLoaderStatus lst;
	gameos_query_loader_status(&lst);
	if (!lst.stub_linked) {
		show_ok_dialog(
			L"The GameOS kernel plugin is not active.\n\n"
			L"Add ur0:tai/gameos_loader.skprx under *KERNEL in ur0:tai/config.txt and restart your system.");
		return;
	}

	g_selected_app_idx = idx;

	paf::wstring prompt = L"Start ";
	prompt += utf8_to_ws(g_apps[idx].title_utf8);
	prompt += L" in GameOS?\n\nProfile: ";
	prompt += gameos_profile_full_label(g_selected_profile);
	show_yesno_dialog(prompt, ACT_LAUNCH_SELECTED_APP);
}

/* ListView item factories */

struct StaticMenuItem {
	const wchar_t *title;
	const char    *icon_tex_id;
	int            has_arrow;
	RowValueKind   val_kind;
	HandlerCB      callback;
};

class StaticMenuFactory : public listview::ItemFactory {
public:
	StaticMenuFactory(const StaticMenuItem *items, int count, PageSlot *slot)
		: m_items(items), m_count(count), m_slot(slot)
	{
	}

	virtual ListItem *Create(CreateParam &param)
	{
		if (param.cell_index < 0 || param.cell_index >= m_count)
			return NULL;

		const StaticMenuItem &it = m_items[param.cell_index];
		const char *tmpl = it.icon_tex_id ? "tmpl_row_icon" : "tmpl_row_plain";

		Plugin::TemplateOpenParam topen;
		if (g_plugin->TemplateOpen(param.parent, IDParam(tmpl), topen) < 0)
			return NULL;

		ListItem *item = (ListItem *)param.parent->GetChild(param.parent->GetChildrenNum() - 1);
		if (!item)
			return NULL;

		Button *btn = (Button *)item->FindChild(IDParam("row_btn"));
		if (btn) {
			btn->SetEventCallback(ButtonBase::CB_BTN_DECIDE, it.callback, NULL);
			if (param.cell_index == 0 && m_slot && !m_slot->first_btn)
				m_slot->first_btn = btn;
		}

		if (it.icon_tex_id) {
			Plane *icon = (Plane *)item->FindChild(IDParam("row_icon"));
			if (icon) {
				intrusive_ptr<graph::Surface> tex = g_plugin->GetTexture(IDParam(it.icon_tex_id));
				if (tex.get()) {
					icon->SetTexture(tex);
					icon->SetColor(math::v4(1.0f, 1.0f, 1.0f, 1.0f));
				}
			}
		}

		Text *title = (Text *)item->FindChild(IDParam("row_title"));
		if (title)
			title->SetString(paf::wstring(it.title));

		Text *val = (Text *)item->FindChild(IDParam("row_value"));
		if (val) {
			if (it.val_kind == ROW_VAL_MANAGE) {
				g_root_manage_val = val;
				val->SetString(gameos_is_installed() ? L"Installed" : L"Not Installed");
			} else if (it.val_kind == ROW_VAL_PROFILE) {
				g_start_profile_val = val;
				val->SetString(paf::wstring(gameos_profile_short_label(g_selected_profile)));
			} else if (it.val_kind == ROW_VAL_SAVESTATES) {
				g_start_savestate_val = val;
				refresh_savestate_value();
			} else {
				val->SetString(L"");
			}
		}

		Plane *arrow = (Plane *)item->FindChild(IDParam("row_arrow"));
		if (arrow && !it.has_arrow)
			arrow->SetColor(math::v4(1.0f, 1.0f, 1.0f, 0.0f));

		return item;
	}

	virtual void Start(StartParam &) {}
	virtual void Stop(StopParam &) {}

	virtual void Dispose(DisposeParam &param)
	{
		if (param.list_item)
			param.list_item->DestroyWidget();
	}

private:
	const StaticMenuItem *m_items;
	int                   m_count;
	PageSlot             *m_slot;
};

static void apply_app_title_widget(int idx)
{
	Text *title = g_app_title_texts[idx];
	if (!title)
		return;

	title->SetString(utf8_to_ws(g_apps[idx].title_utf8));
	if (g_app_meta_state[idx] >= META_READY && !g_apps[idx].is_valid)
		title->SetColor(math::v4(0.6f, 0.6f, 0.6f, 0.7f));
	else
		title->SetColor(math::v4(1.0f, 1.0f, 1.0f, 1.0f));
}

class AppListFactory : public listview::ItemFactory {
public:
	AppListFactory(PageSlot *slot) : m_slot(slot) {}

	virtual ListItem *Create(CreateParam &param)
	{
		int count = g_app_count;
		if (param.cell_index == count) {
			Plugin::TemplateOpenParam topen;
			if (g_plugin->TemplateOpen(param.parent, IDParam("tmpl_row_spacer"), topen) < 0)
				return NULL;
			return (ListItem *)param.parent->GetChild(param.parent->GetChildrenNum() - 1);
		}

		if (param.cell_index < 0 || param.cell_index >= count)
			return NULL;

		Plugin::TemplateOpenParam topen;
		if (g_plugin->TemplateOpen(param.parent, IDParam("tmpl_row_app"), topen) < 0)
			return NULL;

		ListItem *item = (ListItem *)param.parent->GetChild(param.parent->GetChildrenNum() - 1);
		if (!item)
			return NULL;

		int idx = param.cell_index;
		Button *btn = (Button *)item->FindChild(IDParam("row_btn"));
		if (btn) {
			btn->SetEventCallback(
				ButtonBase::CB_BTN_DECIDE, on_app_item_clicked, (void *)(intptr_t)idx);
			if (idx == 0 && m_slot && !m_slot->first_btn)
				m_slot->first_btn = btn;
		}

		Text *title = (Text *)item->FindChild(IDParam("row_title"));
		g_app_title_texts[idx] = title;
		apply_app_title_widget(idx);
		if (g_app_meta_state[idx] == META_READY)
			g_app_meta_state[idx] = META_APPLIED;

		Plane *icon = (Plane *)item->FindChild(IDParam("row_icon"));
		g_app_icon_planes[idx] = icon;
		if (icon) {
			if ((g_app_icon_state[idx] == ICON_READY || g_app_icon_state[idx] == ICON_ATTACHED) &&
			    g_app_surfaces && g_app_surfaces[idx].get()) {
				icon->SetTexture(g_app_surfaces[idx]);
				icon->SetColor(math::v4(1.0f, 1.0f, 1.0f, 1.0f));
				g_app_icon_state[idx] = ICON_ATTACHED;
				g_app_icon_lru[idx]   = ++g_lru_clock;
			} else {
				icon->SetColor(math::v4(1.0f, 1.0f, 1.0f, 0.0f));
			}
		}

		g_app_cell_live[idx] = 1;
		__sync_synchronize();
		return item;
	}

	virtual void Start(StartParam &param)
	{
		if (param.cell_index >= 0 && param.cell_index < g_app_count) {
			g_app_cell_live[param.cell_index] = 1;
			__sync_synchronize();
		}
	}

	virtual void Stop(StopParam &) {}

	virtual void Dispose(DisposeParam &param)
	{
		if (param.cell_index >= 0 && param.cell_index < GAMEOS_MAX_APPS) {
			int idx = param.cell_index;
			g_app_cell_live[idx]   = 0;
			g_app_title_texts[idx] = NULL;
			g_app_icon_planes[idx] = NULL;
			if (g_app_icon_state[idx] == ICON_ATTACHED)
				g_app_icon_state[idx] = ICON_READY;
			__sync_synchronize();
		}
		if (param.list_item)
			param.list_item->DestroyWidget();
	}

private:
	PageSlot *m_slot;
};

static intrusive_ptr<graph::Surface> load_icon_surface_sync(const char *icon_path)
{
	if (!icon_path || !icon_path[0])
		return intrusive_ptr<graph::Surface>();

	LocalFile *lf = new LocalFile();
	if (!lf)
		return intrusive_ptr<graph::Surface>();

	LocalFile::OpenArg oarg;
	oarg.filename = icon_path;
	oarg.flag     = SCE_O_RDONLY;
	oarg.mode     = 0;
	if (lf->Open(&oarg) < 0) {
		delete lf;
		return intrusive_ptr<graph::Surface>();
	}

	paf::common::SharedPtr<File> base_file(lf);
	graph::SurfacePool *pool = graph::SurfacePool::GetPool(0);
	return graph::Surface::Load(pool, base_file, NULL);
}

class SaveStateListFactory : public listview::ItemFactory {
public:
	SaveStateListFactory(PageSlot *slot) : m_slot(slot) {}

	virtual ListItem *Create(CreateParam &param)
	{
		if (param.cell_index == g_savestate_count) {
			Plugin::TemplateOpenParam topen;
			if (g_plugin->TemplateOpen(param.parent, IDParam("tmpl_row_spacer"), topen) < 0)
				return NULL;
			return (ListItem *)param.parent->GetChild(param.parent->GetChildrenNum() - 1);
		}

		if (param.cell_index < 0 || param.cell_index >= g_savestate_count)
			return NULL;

		Plugin::TemplateOpenParam topen;
		if (g_plugin->TemplateOpen(param.parent, IDParam("tmpl_row_savestate"), topen) < 0)
			return NULL;

		ListItem *item = (ListItem *)param.parent->GetChild(param.parent->GetChildrenNum() - 1);
		if (!item)
			return NULL;

		int idx = param.cell_index;
		const GameosSaveStateItem &it = g_savestates[idx];

		Button *btn = (Button *)item->FindChild(IDParam("row_btn"));
		if (btn) {
			btn->SetEventCallback(
				ButtonBase::CB_BTN_DECIDE, on_savestate_item_clicked, (void *)(intptr_t)idx);
			if (idx == 0 && m_slot && !m_slot->first_btn)
				m_slot->first_btn = btn;
		}

		Text *title = (Text *)item->FindChild(IDParam("row_title"));
		if (title)
			title->SetString(utf8_to_ws(it.meta.title_name));

		Text *val = (Text *)item->FindChild(IDParam("row_value"));
		if (val) {
			uint32_t mb10 = (uint32_t)(((uint64_t)it.meta.state_bytes * 10u) >> 20);
			char sub[64];
			sce_paf_snprintf(sub, sizeof(sub), "Slot %u | %u.%u MB",
			                 (unsigned)it.meta.slot,
			                 (unsigned)(mb10 / 10u), (unsigned)(mb10 % 10u));
			val->SetString(utf8_to_ws(sub));
		}

		Plane *icon = (Plane *)item->FindChild(IDParam("row_icon"));
		if (icon) {
			if (!g_ss_surfaces)
				g_ss_surfaces = new intrusive_ptr<graph::Surface>[GAMEOS_MAX_SAVESTATES];
			if (g_ss_surfaces && !g_ss_surfaces[idx].get() && it.icon_path[0])
				g_ss_surfaces[idx] = load_icon_surface_sync(it.icon_path);
			if (g_ss_surfaces && g_ss_surfaces[idx].get()) {
				icon->SetTexture(g_ss_surfaces[idx]);
				icon->SetColor(math::v4(1.0f, 1.0f, 1.0f, 1.0f));
			} else {
				icon->SetColor(math::v4(1.0f, 1.0f, 1.0f, 0.0f));
			}
		}

		return item;
	}

	virtual void Start(StartParam &) {}
	virtual void Stop(StopParam &) {}

	virtual void Dispose(DisposeParam &param)
	{
		if (param.list_item)
			param.list_item->DestroyWidget();
	}

private:
	PageSlot *m_slot;
};

static const StaticMenuItem kRootItems[] = {
	{ L"Manage GameOS", "tex_icon_manage", 1, ROW_VAL_MANAGE,  on_root_manage_clicked },
	{ L"Start GameOS",  "tex_icon_start",  1, ROW_VAL_NONE,    on_root_start_clicked  },
};

static const StaticMenuItem kManageItems[] = {
	{ L"Install", NULL, 0, ROW_VAL_NONE, on_manage_install_clicked },
	{ L"Delete",  NULL, 0, ROW_VAL_NONE, on_manage_delete_clicked  },
};

static const StaticMenuItem kStartItems[] = {
	{ L"Profile",         NULL, 1, ROW_VAL_PROFILE,    on_start_profile_clicked    },
	{ L"Load Save State", NULL, 1, ROW_VAL_SAVESTATES, on_start_savestates_clicked },
	{ L"Memory Test",     NULL, 0, ROW_VAL_NONE,       on_start_memtest_clicked    },
	{ L"Select App...",   NULL, 1, ROW_VAL_NONE,       on_start_select_app_clicked },
};

/* native PAF PopupListView STYLE1 (Settings right-side selection sheet) */

static void on_popup_profile_chosen(int32_t type, Handler *self, Event *e, void *userdata)
{
	(void)type; (void)self; (void)e;
	if (!g_popup_open)
		return;

	int idx = (int)(intptr_t)userdata;
	if (idx >= 0 && idx < (int)GAMEOS_PROFILE_COUNT) {
		g_selected_profile = (GameosProfile)idx;
		refresh_profile_value();
	}

	close_profile_popup();
}

static void on_popup_cancel_event(int32_t type, Handler *self, Event *e, void *userdata)
{
	(void)type; (void)self; (void)e; (void)userdata;
	if (!g_popup_open)
		return;

	if (g_fw)
		g_fw->PlayCommonSE(PAF_COMMON_SE_CANCEL, 1.0f, false);

	close_profile_popup();
}

class ProfilePopupFactory : public listview::ItemFactory {
public:
	virtual ListItem *Create(CreateParam &param)
	{
		if (param.cell_index < 0 || param.cell_index >= (int)GAMEOS_PROFILE_COUNT)
			return NULL;

		Plugin::TemplateOpenParam topen;
		if (g_plugin->TemplateOpen(param.parent, IDParam("tmpl_popup_item"), topen) < 0)
			return NULL;

		ListItem *item = (ListItem *)param.parent->GetChild(param.parent->GetChildrenNum() - 1);
		if (!item)
			return NULL;

		int idx = param.cell_index;
		int is_current = (idx == (int)g_selected_profile);

		Button *btn = (Button *)item->FindChild(IDParam("popup_btn"));
		if (btn) {
			btn->SetString(paf::wstring(gameos_profile_menu_label((GameosProfile)idx)));
			btn->SetEventCallback(
				ButtonBase::CB_BTN_DECIDE,
				on_popup_profile_chosen,
				(void *)(intptr_t)idx);
			if (is_current)
				g_popup_initial_btn = btn;
		}

		Plane *chk = (Plane *)item->FindChild(IDParam("popup_check"));
		if (chk) {
			float alpha = is_current ? 1.0f : 0.0f;
			chk->SetColor(math::v4(1.0f, 1.0f, 1.0f, alpha));
		}

		return item;
	}

	virtual void Start(StartParam &) {}
	virtual void Stop(StopParam &) {}

	virtual void Dispose(DisposeParam &param)
	{
		if (param.list_item)
			param.list_item->DestroyWidget();
	}
};

static void open_profile_popup(void)
{
	if (g_popup_open)
		return;

	Plugin *common_plugin = get_common_resource_plugin();
	if (!common_plugin)
		return;

	sce_paf_snprintf(
		g_popup_page_id, sizeof(g_popup_page_id),
		"page_popup_list_%u", (unsigned)g_popup_seq++);

	Plugin::PageOpenParam popen;
	popen.overwrite_draw_priority = PRIO_POPUP;
	popen.option                  = Plugin::PageOption_Create;
	popen.fade                    = false;
	popen.transition_type         = Plugin::TransitionType_None;

	Scene *sc = common_plugin->PageOpen(IDParam(g_popup_page_id), popen);
	if (!sc)
		return;

	Plugin::TemplateOpenParam topen;
	g_plugin->TemplateOpen(sc, IDParam("tmpl_popup_dim"), topen);
	common_plugin->TemplateOpen(sc, IDParam((uint32_t)POPUP_RCO_TMPL_STYLE1), topen);

	Widget   *dim   = sc->FindChild(IDParam("popup_dim"));
	Widget   *panel = sc->FindChild(IDParam((uint32_t)POPUP_RCO_PANEL));
	ListView *lv    = (ListView *)sc->FindChild(IDParam((uint32_t)POPUP_RCO_LIST_VIEW));

	if (!panel || !lv) {
		Plugin::PageCloseParam pclose;
		pclose.fade            = false;
		pclose.transition_type = Plugin::TransitionType_None;
		common_plugin->PageClose(IDParam(g_popup_page_id), pclose);
		return;
	}

	deactivate_top_scene();

	g_popup_open        = 1;
	g_popup_scene       = sc;
	g_popup_panel       = panel;
	g_popup_dim         = dim;
	g_popup_initial_btn = NULL;

	panel->SetPos(math::v4(0.0f, 0.0f, 0.0f, 0.0f));
	panel->SetSize(math::v4((float)POPUP_PANEL_W, (float)POPUP_PANEL_H, 0.0f, 0.0f));

	float list_h = (float)((int)GAMEOS_PROFILE_COUNT * POPUP_CELL_H);
	lv->SetPos(math::v4(0.0f, 0.0f, 0.0f, 0.0f));
	lv->SetSize(math::v4((float)POPUP_PANEL_W, list_h, 0.0f, 0.0f));
	lv->SetScrollType(ListView::SCROLL_TYPE_VERTICAL);
	lv->InsertSegment(0, 1);
	lv->SetSegmentLayoutType(0, ListView::LAYOUT_TYPE_LIST);
	lv->SetCellSizeDefault(0, math::v4((float)POPUP_PANEL_W, (float)POPUP_CELL_H, 0.0f, 0.0f));
	lv->SetItemFactory(new ProfilePopupFactory());
	lv->InsertCell(0, 0, (size_t)GAMEOS_PROFILE_COUNT);
	lv->SetFocus(0, (int32_t)g_selected_profile, ListView::FOCUS_ALIGN_TYPE_CENTER, NULL);

	if (dim) {
		paf::common::transition::Do(
			0.0f, dim, paf::common::transition::Type_FadeinFast, false, false);
	}
	paf::common::transition::Do(
		0.0f, panel, paf::common::transition::Type_SlideFromRight1, false, false);

	pafWidgetSetModal(panel, PAF_MODAL_CAPTURE, PAF_MODAL_OPT_SHEET);
	panel->AddEventCallback(POPUP_EVENT_BACK, on_popup_cancel_event, NULL);

	if (g_popup_initial_btn)
		pafWidgetSetFocus(g_popup_initial_btn, NULL);
}

static void close_profile_popup(void)
{
	if (!g_popup_open)
		return;

	g_popup_open = 0;

	Scene  *sc    = g_popup_scene;
	Widget *panel = g_popup_panel;
	Widget *dim   = g_popup_dim;

	g_popup_scene       = NULL;
	g_popup_panel       = NULL;
	g_popup_dim         = NULL;
	g_popup_initial_btn = NULL;

	if (panel)
		pafWidgetSetModal(panel, PAF_MODAL_OFF, 0);

	float dur = 0.0f;
	if (panel) {
		dur = paf::common::transition::DoReverse(
			0.0f, panel, paf::common::transition::Type_SlideFromRight1, false, false);
	}
	if (dim) {
		paf::common::transition::DoReverse(
			0.0f, dim, paf::common::transition::Type_FadeinFast, false, false);
	}
	if (sc) {
		if (dur > 0.0f)
			pafWidgetSetDestroyTimer(sc, dur);
		Plugin::PageCloseParam pclose;
		pclose.fade            = false;
		pclose.transition_type = Plugin::TransitionType_None;
		get_common_resource_plugin()->PageClose(IDParam(g_popup_page_id), pclose);
	}

	g_transition_until_us = sceKernelGetProcessTimeWide() + (SceUInt64)POPUP_GUARD_US;
	g_reactivate_top = 1;
}

static void refresh_root_status(void)
{
	if (g_root_manage_val)
		g_root_manage_val->SetString(gameos_is_installed() ? L"Installed" : L"Not Installed");
}

static void refresh_profile_value(void)
{
	if (g_start_profile_val)
		g_start_profile_val->SetString(paf::wstring(gameos_profile_short_label(g_selected_profile)));
}

static void refresh_savestate_value(void)
{
	if (!g_start_savestate_val)
		return;

	if (g_savestate_count <= 0) {
		g_start_savestate_val->SetString(L"None");
	} else {
		char buf[32];
		sce_paf_snprintf(buf, sizeof(buf), "%d Saved", g_savestate_count);
		g_start_savestate_val->SetString(utf8_to_ws(buf));
	}
}

/* page stack with native PAF transitions */

static const char *page_id_for_kind(PageKind kind)
{
	switch (kind) {
	case PAGE_ROOT:       return "page_root";
	case PAGE_MANAGE:     return "page_manage";
	case PAGE_START:      return "page_start";
	case PAGE_APPS:       return "page_apps";
	case PAGE_SAVESTATES: return "page_savestates";
	default:              return "page_root";
	}
}

static const wchar_t *page_title_for_kind(PageKind kind)
{
	switch (kind) {
	case PAGE_ROOT:       return L"GameOS";
	case PAGE_MANAGE:     return L"Manage GameOS";
	case PAGE_START:      return L"Start GameOS";
	case PAGE_APPS:       return L"Select App";
	case PAGE_SAVESTATES: return L"Load Save State";
	default:              return L"GameOS";
	}
}

static void reset_app_view_bindings(void)
{
	g_apps_list_view      = NULL;
	g_apps_cells_inserted = 0;

	for (int i = 0; i < GAMEOS_MAX_APPS; i++) {
		g_app_cell_live[i]   = 0;
		g_app_title_texts[i] = NULL;
		g_app_icon_planes[i] = NULL;
		if (g_app_icon_state[i] == ICON_ATTACHED)
			g_app_icon_state[i] = ICON_READY;
	}
	__sync_synchronize();
}

static void setup_page_list(PageSlot &slot)
{
	ListView *lv = (ListView *)slot.scene->FindChild(IDParam("list_view"));
	if (!lv)
		return;

	lv->SetScrollType(ListView::SCROLL_TYPE_VERTICAL);
	lv->InsertSegment(0, 1);
	lv->SetSegmentLayoutType(0, ListView::LAYOUT_TYPE_LIST);
	lv->SetCellSizeDefault(0, math::v4((float)LIST_CELL_W, (float)LIST_CELL_H, 0.0f, 0.0f));

	if (slot.kind == PAGE_APPS) {
		reset_app_view_bindings();
		g_apps_list_view = lv;
		lv->SetItemFactory(new AppListFactory(&slot));

		start_app_lazy_worker();
		if (g_enum_done && g_app_count > 0) {
			lv->InsertCell(0, 0, g_app_count + 1);
			g_apps_cells_inserted = 1;
		}
		return;
	}

	if (slot.kind == PAGE_SAVESTATES) {
		lv->SetItemFactory(new SaveStateListFactory(&slot));
		if (g_savestate_count > 0)
			lv->InsertCell(0, 0, g_savestate_count + 1);
		return;
	}

	if (slot.kind == PAGE_START)
		g_savestate_count = gameos_scan_savestates(g_savestates, GAMEOS_MAX_SAVESTATES);

	const StaticMenuItem *items = kRootItems;
	int count = (int)(sizeof(kRootItems) / sizeof(kRootItems[0]));

	if (slot.kind == PAGE_MANAGE) {
		items = kManageItems;
		count = (int)(sizeof(kManageItems) / sizeof(kManageItems[0]));
	} else if (slot.kind == PAGE_START) {
		items = kStartItems;
		count = (int)(sizeof(kStartItems) / sizeof(kStartItems[0]));
	}

	lv->SetItemFactory(new StaticMenuFactory(items, count, &slot));
	lv->InsertCell(0, 0, count);
}

static void push_page(PageKind kind)
{
	if (g_stack_depth >= MAX_NAV_DEPTH)
		return;
	if (g_stack_depth > 0 && g_stack[g_stack_depth - 1].kind == kind)
		return;

	const char *pid = page_id_for_kind(kind);
	if (g_plugin->PageRoot(IDParam(pid)) != NULL)
		return;

	PageSlot &slot = g_stack[g_stack_depth];
	sce_paf_memset(&slot, 0, sizeof(slot));
	slot.kind    = kind;
	slot.page_id = pid;

	/* lower draw priority renders on top (CommonGuiDialog = 8, bg = PRIO_BG) */
	Plugin::PageOpenParam popen;
	popen.overwrite_draw_priority = PRIO_PAGE_BASE - g_stack_depth * PRIO_PAGE_STEP;
	if (g_stack_depth > 0) {
		popen.fade            = false;
		popen.transition_type = Plugin::TransitionType_SlideFromRight;
	} else {
		popen.fade            = true;
		popen.fade_time_ms    = PAGE_ROOT_FADE_MS;
		popen.transition_type = Plugin::TransitionType_None;
	}

	slot.scene = g_plugin->PageOpen(IDParam(slot.page_id), popen);
	if (!slot.scene)
		return;

	if (g_stack_depth > 0) {
		PageSlot &prev = g_stack[g_stack_depth - 1];
		if (prev.scene) {
			prev.scene->SetActivate(false);
			prev.scene->Hide(paf::common::transition::Type_SlideFromLeft1);
		}
		arm_transition_guard();
	}

	Text *hdr = (Text *)slot.scene->FindChild(IDParam("header_title"));
	if (hdr)
		hdr->SetString(paf::wstring(page_title_for_kind(kind)));

	Widget *back = slot.scene->FindChild(IDParam("corner_back"));
	if (back)
		back->SetEventCallback(ButtonBase::CB_BTN_DECIDE, on_back_clicked, NULL);

	setup_page_list(slot);
	g_stack_depth++;

	if (slot.first_btn)
		pafWidgetSetFocus(slot.first_btn, NULL);
}

static void pop_page(void)
{
	if (g_stack_depth <= 1)
		return;

	PageSlot top = g_stack[g_stack_depth - 1];
	g_stack_depth--;

	if (top.kind == PAGE_APPS) {
		reset_app_view_bindings();
	} else if (top.kind == PAGE_START) {
		g_start_profile_val   = NULL;
		g_start_savestate_val = NULL;
	} else if (top.kind == PAGE_SAVESTATES) {
		if (g_ss_surfaces) {
			for (int i = 0; i < GAMEOS_MAX_SAVESTATES; i++)
				g_ss_surfaces[i] = intrusive_ptr<graph::Surface>();
		}
	}

	if (top.scene)
		top.scene->SetActivate(false);

	Plugin::PageCloseParam pclose;
	pclose.fade            = false;
	pclose.transition_type = Plugin::TransitionType_SlideFromRight;
	g_plugin->PageClose(IDParam(top.page_id), pclose);

	PageSlot &parent = g_stack[g_stack_depth - 1];
	if (parent.scene) {
		parent.scene->Show(paf::common::transition::Type_SlideFromLeft1);
		parent.scene->SetActivate(true);
	}

	arm_transition_guard();

	if (parent.kind == PAGE_ROOT) {
		refresh_root_status();
	} else if (parent.kind == PAGE_START) {
		refresh_profile_value();
		g_savestate_count = gameos_scan_savestates(g_savestates, GAMEOS_MAX_SAVESTATES);
		refresh_savestate_value();
	}

	Widget *focus_w = parent.last_focused_btn ? parent.last_focused_btn : parent.first_btn;
	if (focus_w)
		pafWidgetSetFocus(focus_w, NULL);
}

/* per-frame main-thread poll */

static void handle_deferred_action(void)
{
	PendingAction act = g_deferred_action;
	if (act == ACT_NONE)
		return;

	g_deferred_action = ACT_NONE;

	switch (act) {
	case ACT_DO_DELETE:
		start_manage_worker(WORK_DELETE);
		break;
	case ACT_OPEN_SELECT_APP:
		push_page(PAGE_APPS);
		break;
	case ACT_LAUNCH_SELECTED_APP:
		if (g_selected_app_idx >= 0 && g_selected_app_idx < g_app_count)
			request_boot_self(g_apps[g_selected_app_idx].eboot_path);
		break;
	case ACT_LOAD_SELECTED_STATE:
		if (g_selected_ss_idx >= 0 && g_selected_ss_idx < g_savestate_count)
			start_manage_worker(WORK_LOAD_STATE);
		break;
	default:
		break;
	}
}

static void handle_worker_completion(void)
{
	if (g_worker_kind == WORK_NONE || !g_worker_done)
		return;

	WorkerKind done_kind = g_worker_kind;
	g_worker_kind = WORK_NONE;
	g_worker_done = 0;

	close_waiting_dialog();
	refresh_root_status();

	if (done_kind == WORK_INSTALL) {
		if (g_worker_ret != 0 || !g_install_res.ok) {
			const char *err = g_install_res.error_msg[0]
			                ? g_install_res.error_msg
			                : "Failed to install GameOS.";
			show_ok_dialog(utf8_to_ws(err));
			return;
		}

		GameosLoaderStatus lst;
		gameos_query_loader_status(&lst);

		char msg[256];
		const char *fw_label = g_install_res.fw_tag[0] ? g_install_res.fw_tag : "CEX";
		if (lst.stub_linked) {
			sce_paf_snprintf(
				msg, sizeof(msg),
				"GameOS (%s) has been installed.", fw_label);
		} else {
			sce_paf_snprintf(
				msg, sizeof(msg),
				"GameOS (%s) has been installed.\n\n"
				"Add ur0:tai/gameos_loader.skprx under *KERNEL in ur0:tai/config.txt "
				"and restart your system.",
				fw_label);
		}
		show_ok_dialog(utf8_to_ws(msg));
		return;
	}

	if (done_kind == WORK_DELETE) {
		if (g_worker_ret == 0) {
			show_ok_dialog(L"GameOS has been deleted.");
		} else {
			const char *err = g_delete_err[0] ? g_delete_err : "Failed to delete GameOS.";
			show_ok_dialog(utf8_to_ws(err));
		}
		return;
	}

	if (done_kind == WORK_LOAD_STATE) {
		if (g_worker_ret == 0 && g_selected_ss_idx >= 0 && g_selected_ss_idx < g_savestate_count) {
			g_app_worker_stop = 1;
			g_load_requested  = 1;
			g_fw->RequestShutdown();
		} else {
			const char *err = g_load_err[0] ? g_load_err : "Failed to prepare save state.";
			show_ok_dialog(utf8_to_ws(err));
		}
	}
}

static void evict_offscreen_icon_surfaces(void)
{
	if (!g_app_surfaces)
		return;

	int count = g_app_count;
	while (g_cached_icon_count >= ICON_CACHE_MAX) {
		int victim = INVALID_APP_IDX;
		uint32_t oldest = 0xFFFFFFFFu;

		for (int i = 0; i < count; i++) {
			if (g_app_cell_live[i])
				continue;
			if (g_app_icon_state[i] != ICON_READY && g_app_icon_state[i] != ICON_ATTACHED)
				continue;
			if (!g_app_surfaces[i].get())
				continue;

			if (g_app_icon_lru[i] <= oldest) {
				oldest = g_app_icon_lru[i];
				victim = i;
			}
		}

		if (victim < 0)
			break;

		g_app_surfaces[victim] = intrusive_ptr<graph::Surface>();
		__sync_synchronize();
		g_app_icon_state[victim] = ICON_EVICTED;
		__sync_sub_and_fetch(&g_cached_icon_count, 1);
	}
}

static void update_lazy_app_list(void)
{
	if (g_stack_depth <= 0 || g_stack[g_stack_depth - 1].kind != PAGE_APPS)
		return;

	if (g_apps_list_view && g_enum_done && !g_apps_cells_inserted) {
		int count = g_app_count;
		g_apps_cells_inserted = 1;
		if (count > 0) {
			g_apps_list_view->InsertCell(0, 0, count + 1);
			PageSlot &slot = g_stack[g_stack_depth - 1];
			if (slot.first_btn)
				pafWidgetSetFocus(slot.first_btn, NULL);
		}
	}

	int count = g_app_count;
	if (count <= 0)
		return;

	int meta_applied = 0;
	for (int i = 0; i < count && meta_applied < META_UPDATES_PER_FRAME; i++) {
		if (g_app_meta_state[i] != META_READY)
			continue;
		if (!g_app_title_texts[i])
			continue;

		apply_app_title_widget(i);
		g_app_meta_state[i] = META_APPLIED;
		meta_applied++;
	}

	int icons_attached = 0;
	for (int i = 0; i < count && icons_attached < ICONS_PER_FRAME; i++) {
		if (g_app_icon_state[i] != ICON_READY)
			continue;
		if (!g_app_icon_planes[i] || !g_app_surfaces || !g_app_surfaces[i].get())
			continue;

		g_app_icon_planes[i]->SetTexture(g_app_surfaces[i]);
		g_app_icon_planes[i]->SetColor(math::v4(1.0f, 1.0f, 1.0f, 1.0f));
		g_app_icon_state[i] = ICON_ATTACHED;
		g_app_icon_lru[i]   = ++g_lru_clock;
		icons_attached++;
	}

	evict_offscreen_icon_surfaces();
}

static void on_ui_poll(void *userdata)
{
	(void)userdata;

	if (g_reactivate_top && !dialog_is_open() && !g_popup_open) {
		g_reactivate_top = 0;
		activate_top_scene();
	}

	handle_deferred_action();
	handle_worker_completion();
	update_lazy_app_list();
}

/* plugin entry and main loop */

/*
 * Mirrors 3.650.011-TOOL SceShell's DevKit expiration watermark (0x81146DC8..0x81146F6C):
 * empty overlay page opened at draw priority 6 (above pages, popups, and CommonGuiDialog),
 * with a content-sized, left-aligned, 20 pt bold white Text widget on solid red BackColor
 * anchored at (-465, -252).
 */
static void open_dev_notice_overlay(Plugin *plugin)
{
	Plugin::PageOpenParam param;
	param.overwrite_draw_priority = PRIO_DEV_NOTICE;
	param.fade                    = false;
	param.transition_type         = Plugin::TransitionType_None;

	g_notice_scene = plugin->PageOpen(IDParam("page_dev_notice"), param);
	if (!g_notice_scene)
		return;

	g_notice_scene->SetActivate(false);

	Text *notice = new Text(g_notice_scene, NULL);
	if (!notice)
		return;

	notice->SetStyleAttribute(
		graph::TextStyleAttribute_Color, 0, 0, math::v4(1.0f, 1.0f, 1.0f, 1.0f));
	notice->SetStyleAttribute(graph::TextStyleAttribute_Bold, 0, 0, true);
	notice->SetStyleAttribute(graph::TextStyleAttribute_Point, 0, 0, DEV_NOTICE_FONT_PT);
	notice->SetAdjust(Widget::ADJUST_CONTENT, Widget::ADJUST_CONTENT, Widget::ADJUST_NONE);
	notice->SetAlign(Widget::ALIGN_LEFT, Widget::ALIGN_CENTER, Widget::ALIGN_NONE, NULL);
	notice->SetPos(math::v4(DEV_NOTICE_POS_X, DEV_NOTICE_POS_Y, 0.0f, 0.0f));
	notice->SetStyleAttribute(
		graph::TextStyleAttribute_BackColor, 0, 0, math::v4(1.0f, 0.0f, 0.0f, 1.0f));
	notice->SetString(L"\u2605 DEVELOPER USE ONLY");
}

static void on_plugin_ready(Plugin *plugin)
{
	g_plugin = plugin;

	Plugin::PageOpenParam bg_param;
	bg_param.overwrite_draw_priority = PRIO_BG;
	g_bg_scene = plugin->PageOpen(IDParam("page_bg"), bg_param);

	open_dev_notice_overlay(plugin);
	push_page(PAGE_ROOT);
	paf::common::MainThreadCallList::Register(on_ui_poll, NULL);
}

int gameos_launcher_main(void)
{
	Framework::InitParam fw_param;
	fw_param.mode                   = Framework::Mode_Normal;
	fw_param.surface_pool_size      = SURF_POOL_SZ;
	fw_param.text_surface_pool_size = TEXT_POOL_SZ;
	fw_param.screen_width           = SCREEN_W;
	fw_param.screen_height          = SCREEN_H;
	fw_param.allow_button_control   = true;
	fw_param.graphics_option        = FW_GFX_OPT;

	void *fw_mem = sce_paf_malloc(sizeof(Framework));
	if (!fw_mem)
		return UI_ERR_NO_MEM;

	g_fw = new (fw_mem) Framework(fw_param);
	g_fw->LoadCommonResourceSync();

	Plugin::InitParam pl_param;
	pl_param.name          = "gameos_plugin";
	pl_param.caller_name   = "__main__";
	pl_param.resource_file = "app0:gameos_plugin.rco";
	pl_param.start_func    = on_plugin_ready;
	Plugin::LoadSync(pl_param);

	g_fw->Run();

	g_app_worker_stop = 1;

	if (g_load_requested && g_selected_ss_idx >= 0 && g_selected_ss_idx < g_savestate_count)
		gameos_execute_load_state(&g_savestates[g_selected_ss_idx]);
	else if (g_boot_requested)
		gameos_execute_boot(g_selected_profile);

	return UI_OK;
}
