/* SPDX-License-Identifier: GPL-3.0-or-later */

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <psp2kern/ctrl.h>
#include <psp2kern/display.h>
#include <psp2kern/kernel/sysclib.h>
#include <psp2kern/kernel/threadmgr.h>
#include <taihen.h>

#include "../../include/gameos_365_api.h"
#include "font_ter_u14b.h"
#include "overlay.h"

enum {
	HUD_W           = 252,
	HUD_H           = 94,
	HUD_X           = 10,
	HUD_Y           = 10,

	OSD_W           = 236,
	OSD_H           = 30,
	OSD_TOP_MIN_W   = 760,

	VOL_MAX_STEPS   = 30,
	VOL_AVLS_MAX    = 21,
	VOL_DEFAULT     = 21,

	/* native SceShell Quick Menu (impose_psmenu.cpp) brightness scale */
	BRT_LEGACY_MAX  = 20,
	BRT_MIN         = 21,
	BRT_SPAN        = 65515,
	BRT_MAX_DEFAULT = 65536,
	BRT_KEY_STEP    = 4094,
	BRT_SNAP_MARGIN = 512,
	BRT_SEGMENTS    = 16,

	EXIT_W          = 320,
	EXIT_H          = 56,

	CORNER_R        = 6,

	FB_MIN_W        = 320,
	FB_MIN_H        = 200,
	MAX_KERNEL_MODS = 96,
	MODLIST_ALL     = 0xFF,

	OVERLAY_PRIO    = 0x3C,
	OVERLAY_STACK   = 0x3000,

	HUD_PIXELS      = HUD_W * HUD_H,
	OSD_PIXELS      = OSD_W * OSD_H,
	EXIT_PIXELS     = EXIT_W * EXIT_H,
};

#define TOTAL_BUF_BYTES			(((uint32_t)HUD_PIXELS * 2u + (uint32_t)OSD_PIXELS * 2u + (uint32_t)EXIT_PIXELS) * 4u)
#define TOTAL_BUF_ALLOC			((TOTAL_BUF_BYTES + 0xFFFu) & ~0xFFFu)

#define KMEM_TYPE_RW			0x1020D006u	/* SCE_KERNEL_MEMBLOCK_TYPE_KERNEL_RW */
#define NID_LIB_DISPLAY_DRIVER	0x9FED47ACu
#define NID_DISPLAY_SET_FB_INT	0x16466675u
#define USER_FB_MIN_ADDR		0x40000000u
#define HALF_MIB				(512u * 1024u)

#define INVALID_UID				(-1)
#define PID_CURRENT				(-1)

/* polling, metrics, and OSD timings (microseconds) */
#define POLL_INTERVAL_US		25000u
#define METRICS_INTERVAL_US		500000u
#define VOL_REPEAT_DELAY_US		550000u
#define VOL_REPEAT_RATE_US		100000u
#define VOL_MUTE_HOLD_US		800000u
#define BRT_REPEAT_DELAY_US		450000u
#define BRT_REPEAT_RATE_US		100000u
#define OSD_TIMEOUT_US			2000000u
#define FPS_WINDOW_US			250000u
#define FPS_DECAY_US			1000000ULL
#define FPS_MAX_DT_US			2000000ULL
#define CPU_MIN_DT_US			50000ULL
#define CPU_MAX_DT_US			10000000ULL

enum {
	VOL_INPUT_NONE =  0,
	VOL_INPUT_UP   =  1,
	VOL_INPUT_DOWN = -1,
	VOL_INPUT_BOTH =  2,
};

enum {
	BRT_INPUT_NONE =  0,
	BRT_INPUT_UP   =  1,
	BRT_INPUT_DOWN = -1,
};

#define RGBA(r, g, b, a) \
	((uint32_t)(r) | ((uint32_t)(g) << 8) | ((uint32_t)(b) << 16) | ((uint32_t)(a) << 24))

#define COL_BG			RGBA( 14,  18,  24, 255)
#define COL_BORDER		RGBA( 46,  58,  76, 255)
#define COL_DIVIDER		RGBA( 36,  48,  64, 255)
#define COL_TEXT		RGBA(238, 244, 255, 255)
#define COL_MUTED		RGBA(140, 156, 180, 255)
#define COL_CYAN		RGBA(110, 198, 255, 255)
#define COL_MINT		RGBA(124, 212, 160, 255)
#define COL_VIOLET		RGBA(184, 152, 255, 255)
#define COL_BAR_TRACK	RGBA( 28,  36,  48, 255)
#define COL_BAR_BORDER	RGBA( 52,  66,  86, 255)
#define COL_VOL_ACTIVE	RGBA( 76, 201, 240, 255)
#define COL_VOL_AVLS	RGBA(245, 166,  35, 255)
#define COL_BRT_ACTIVE	RGBA(250, 204,  72, 255)
#define COL_OSD_DIM		RGBA( 38,  48,  64, 255)
#define COL_OSD_LOCKED	RGBA( 24,  28,  36, 255)
#define COL_RED			RGBA(244,  78,  86, 255)
#define COL_YELLOW		RGBA(246, 204,  70, 255)
#define COL_GREEN		RGBA( 74, 222, 128, 255)

static const uint8_t s_corner_inset[CORNER_R] = { 5, 3, 2, 1, 1, 0 };

typedef int (*avcfg_display_on_fn)(void);
typedef int (*avcfg_set_brightness_fn)(unsigned int brightness);
typedef int (*avcfg_set_vol_fn)(int volume);
typedef int (*avcfg_mute_on_fn)(void);
typedef int (*avcfg_write_reg_vol_fn)(int volume);

static avcfg_display_on_fn     g_av_display_on     = NULL;
static avcfg_set_brightness_fn g_av_set_brightness = NULL;
static avcfg_set_vol_fn        g_av_set_vol        = NULL;
static avcfg_mute_on_fn        g_av_mute_on        = NULL;
static avcfg_write_reg_vol_fn  g_av_write_reg_vol  = NULL;

static SceUID             g_buf_uid         = INVALID_UID;
static uint32_t          *g_hud_buf[2]      = { NULL, NULL };
static uint32_t          *g_osd_buf[2]      = { NULL, NULL };
static uint32_t          *g_exit_buf        = NULL;
static volatile int       g_hud_front       = 0;
static volatile int       g_osd_front       = 0;

static volatile int       g_hud_visible     = 0;
static volatile int       g_osd_visible     = 0;
static volatile int       g_exiting_visible = 0;
static volatile int       g_running         = 0;
static int                g_primary_head    = 0;
static int                g_is_12h          = 0;
static SceDisplayFrameBuf g_last_fb;
static volatile int       g_last_fb_valid   = 0;

static SceUID             g_thread_uid      = INVALID_UID;
static SceUID             g_disp_hook       = INVALID_UID;
static tai_hook_ref_t     g_disp_hook_ref   = 0;

/* FPS state (updated in display hook, read in overlay thread) */
static uint64_t           g_fps_last_ts     = 0;
static uint32_t           g_fps_accum_us    = 0;
static uint32_t           g_fps_frames      = 0;
static volatile uint32_t  g_fps_val         = 0;

/* CPU idle tracking */
static uint64_t           g_cpu_prev_ts      = 0;
static uint64_t           g_cpu_prev_idle[4] = { 0, 0, 0, 0 };
static uint32_t           g_cpu_pct[4]       = { 0, 0, 0, 0 };

/* sampled metrics */
static uint32_t           g_batt_pct        = 100;
static int                g_batt_charging   = 0;
static uint32_t           g_ram_used_mb     = 0;
static uint32_t           g_ram_total_mb    = 482;
static uint32_t           g_cdram_used_mb   = 0;
static uint32_t           g_cdram_total_mb  = 128;
static GameosDateTime     g_local_dt;

/* volume and brightness state */
static int                g_vol_level       = VOL_DEFAULT;
static int                g_vol_avls        = 0;
static int                g_vol_muted       = 0;
static int                g_vol_dirty       = 0;

static uint32_t           g_brt_level       = BRT_MAX_DEFAULT;
static uint32_t           g_brt_max         = BRT_MAX_DEFAULT;
static int                g_brt_dirty       = 0;

static uint64_t           g_osd_until       = 0;

typedef struct Canvas {
	uint32_t *px;
	int       w;
	int       h;
} Canvas;

typedef struct VolInputState {
	int      dir;
	uint64_t hold_start;
	uint64_t next_repeat;
	int      mute_fired;
} VolInputState;

typedef struct BrtInputState {
	int      dir;
	uint64_t next_repeat;
} BrtInputState;

/* unsigned division without libgcc (-nostdlib) */
static uint32_t u32_div(uint32_t n, uint32_t d)
{
	if (d == 0)
		return 0;

	uint32_t q = 0;
	uint32_t r = 0;

	for (int i = 31; i >= 0; i--) {
		r = (r << 1) | ((n >> i) & 1u);
		if (r >= d) {
			r -= d;
			q |= (1u << i);
		}
	}

	return q;
}

static uint32_t scale_gyr_color(uint32_t val, uint32_t max_val)
{
	if (max_val == 0)
		return COL_GREEN;
	if (val > max_val)
		val = max_val;

	uint32_t v = u32_div(val * 255u, max_val);
	uint32_t r, g, b;

	if (v <= 127u) {
		r = 74u  + u32_div(v * 172u, 127u);
		g = 222u;
		b = 128u - u32_div(v * 58u,  127u);
	} else {
		r = 246u;
		g = 222u - u32_div((v - 127u) * 144u, 128u);
		b = 70u;
	}

	return RGBA(r, g, b, 255);
}

static int corner_inset(int y, int h)
{
	if (y < CORNER_R)
		return s_corner_inset[y];
	if (y >= h - CORNER_R)
		return s_corner_inset[h - 1 - y];
	return 0;
}

/* 2D canvas primitives */

static inline void cv_put(const Canvas *c, int x, int y, uint32_t col)
{
	if ((unsigned)x < (unsigned)c->w && (unsigned)y < (unsigned)c->h)
		c->px[y * c->w + x] = col;
}

static void cv_fill_rect(const Canvas *c, int x, int y, int w, int h, uint32_t col)
{
	if (x < 0) {
		w += x;
		x = 0;
	}
	if (y < 0) {
		h += y;
		y = 0;
	}
	if (x + w > c->w)
		w = c->w - x;
	if (y + h > c->h)
		h = c->h - y;
	if (w <= 0 || h <= 0)
		return;

	for (int yy = 0; yy < h; yy++) {
		uint32_t *row = c->px + (y + yy) * c->w + x;
		for (int xx = 0; xx < w; xx++)
			row[xx] = col;
	}
}

static void cv_fill_panel(const Canvas *c, uint32_t bg, uint32_t border)
{
	for (int y = 0; y < c->h; y++) {
		int inset      = corner_inset(y, c->h);
		int prev_inset = 0;
		if (y > 0 && y < CORNER_R)
			prev_inset = s_corner_inset[y - 1];
		else if (y < c->h - 1 && y >= c->h - CORNER_R)
			prev_inset = s_corner_inset[c->h - 2 - y];

		uint32_t *row = c->px + y * c->w;
		int x0 = inset;
		int x1 = c->w - 1 - inset;

		for (int x = 0; x < c->w; x++) {
			int is_outside = (x < x0 || x > x1);
			int is_edge    = (y == 0 || y == c->h - 1 || x == x0 || x == x1);
			int is_corner  = (prev_inset > inset && (x < prev_inset || x > c->w - 1 - prev_inset));

			if (is_outside)
				row[x] = bg;
			else if (is_edge || is_corner)
				row[x] = border;
			else
				row[x] = bg;
		}
	}
}

static void cv_draw_char(const Canvas *c, int x, int y, char ch, uint32_t fg)
{
	if (ch < GAMEOS_FONT_FIRST || ch > GAMEOS_FONT_LAST)
		ch = ' ';
	if (ch == ' ')
		return;

	const uint8_t *glyph = g_font_ter_u14b[(unsigned)(ch - GAMEOS_FONT_FIRST)];

	for (int row = 0; row < GAMEOS_FONT_H; row++) {
		int py = y + row;
		if ((unsigned)py >= (unsigned)c->h)
			continue;

		uint8_t bits = glyph[row];
		if (!bits)
			continue;

		uint32_t *dst = c->px + py * c->w;
		for (int col = 0; col < GAMEOS_FONT_W; col++) {
			if ((bits & (0x80u >> col)) == 0)
				continue;

			int px = x + col;
			if ((unsigned)px < (unsigned)c->w)
				dst[px] = fg;
		}
	}
}

static void cv_draw_str(const Canvas *c, int x, int y, uint32_t fg, const char *s)
{
	while (*s) {
		cv_draw_char(c, x, y, *s++, fg);
		x += GAMEOS_FONT_W;
	}
}

static void cv_draw_str_2x(const Canvas *c, int x, int y, uint32_t fg, const char *s)
{
	for (int cx = x; *s; s++, cx += GAMEOS_FONT_W * 2) {
		char ch = *s;
		if (ch < GAMEOS_FONT_FIRST || ch > GAMEOS_FONT_LAST)
			continue;

		const uint8_t *g = g_font_ter_u14b[(unsigned char)ch - GAMEOS_FONT_FIRST];

		for (int row = 0; row < GAMEOS_FONT_H; row++) {
			uint8_t bits = g[row];
			if (!bits)
				continue;

			int py = y + row * 2;
			for (int col = 0; col < GAMEOS_FONT_W; col++) {
				if ((bits & (0x80u >> col)) == 0)
					continue;

				int px = cx + col * 2;
				cv_put(c, px,     py,     fg);
				cv_put(c, px + 1, py,     fg);
				cv_put(c, px,     py + 1, fg);
				cv_put(c, px + 1, py + 1, fg);
			}
		}
	}
}

static void cv_printf(const Canvas *c, int x, int y, uint32_t fg, const char *fmt, ...)
{
	char tmp[64];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(tmp, sizeof(tmp), fmt, ap);
	va_end(ap);

	cv_draw_str(c, x, y, fg, tmp);
}

static void cv_draw_usage_bar(
	const Canvas *c,
	int x, int y, int w, int h,
	uint32_t used, uint32_t total,
	uint32_t fill_col)
{
	cv_fill_rect(c, x,     y,     w,     h,     COL_BAR_BORDER);
	cv_fill_rect(c, x + 1, y + 1, w - 2, h - 2, COL_BAR_TRACK);

	if (total == 0)
		return;
	if (used > total)
		used = total;

	int inner_w = w - 2;
	int fill_w  = (int)u32_div(used * (uint32_t)inner_w, total);

	if (used > 0 && fill_w == 0)
		fill_w = 1;
	if (fill_w > 0)
		cv_fill_rect(c, x + 1, y + 1, fill_w, h - 2, fill_col);
}

static void cv_draw_battery_icon(
	const Canvas *c,
	int x, int y,
	uint32_t pct,
	int charging,
	uint32_t col)
{
	const int bw = 22;
	const int bh = 11;

	/* body outline and terminal nub */
	cv_fill_rect(c, x,          y,          bw, 1,  COL_TEXT);
	cv_fill_rect(c, x,          y + bh - 1, bw, 1,  COL_TEXT);
	cv_fill_rect(c, x,          y,          1,  bh, COL_TEXT);
	cv_fill_rect(c, x + bw - 1, y,          1,  bh, COL_TEXT);
	cv_fill_rect(c, x + bw,     y + 3,      2,  5,  COL_TEXT);

	if (pct > 100u)
		pct = 100u;

	int fill_max = bw - 4;
	int fill_w   = (int)u32_div(pct * (uint32_t)fill_max, 100u);

	if (pct > 0 && fill_w == 0)
		fill_w = 1;
	if (fill_w > 0)
		cv_fill_rect(c, x + 2, y + 2, fill_w, bh - 4, col);

	if (charging) {
		cv_fill_rect(c, x + 8,  y + 5, 7, 1, COL_TEXT);
		cv_fill_rect(c, x + 11, y + 2, 1, 7, COL_TEXT);
	}
}

static void cv_draw_speaker_icon(const Canvas *c, int x, int y, int muted, uint32_t col)
{
	cv_fill_rect(c, x, y + 4, 4, 6, col);

	for (int i = 0; i < 5; i++)
		cv_fill_rect(c, x + 4 + i, y + 4 - i, 1, 6 + i * 2, col);

	if (muted) {
		for (int i = 0; i < 7; i++) {
			cv_put(c, x + 11 + i, y + 3 + i, COL_RED);
			cv_put(c, x + 12 + i, y + 3 + i, COL_RED);
			cv_put(c, x + 17 - i, y + 3 + i, COL_RED);
			cv_put(c, x + 16 - i, y + 3 + i, COL_RED);
		}
		return;
	}

	cv_fill_rect(c, x + 12, y + 4,  1, 6,  col);
	cv_put(c,       x + 11, y + 3,         col);
	cv_put(c,       x + 11, y + 10,        col);

	cv_fill_rect(c, x + 15, y + 2,  1, 10, col);
	cv_put(c,       x + 14, y + 1,         col);
	cv_put(c,       x + 14, y + 12,        col);
}

static void cv_draw_sun_icon(const Canvas *c, int x, int y, uint32_t col)
{
	int cx = x + 7;
	int cy = y + 7;

	/* center disc (5x5 with clipped corners) */
	cv_fill_rect(c, cx - 2, cy - 1, 5, 3, col);
	cv_fill_rect(c, cx - 1, cy - 2, 3, 5, col);

	/* cardinal rays (N, S, W, E) */
	cv_fill_rect(c, cx,     cy - 6, 1, 3, col);
	cv_fill_rect(c, cx,     cy + 4, 1, 3, col);
	cv_fill_rect(c, cx - 6, cy,     3, 1, col);
	cv_fill_rect(c, cx + 4, cy,     3, 1, col);

	/* diagonal rays (NW, NE, SW, SE) */
	cv_put(c, cx - 3, cy - 3, col);
	cv_put(c, cx - 4, cy - 4, col);
	cv_put(c, cx + 3, cy - 3, col);
	cv_put(c, cx + 4, cy - 4, col);
	cv_put(c, cx - 3, cy + 3, col);
	cv_put(c, cx - 4, cy + 4, col);
	cv_put(c, cx + 3, cy + 3, col);
	cv_put(c, cx + 4, cy + 4, col);
}

/* overlay surface renderers */

static void render_hud(void)
{
	int back = 1 - g_hud_front;
	Canvas c = { g_hud_buf[back], HUD_W, HUD_H };

	cv_fill_panel(&c, COL_BG, COL_BORDER);

	/* row 1: FPS, local time, battery */
	uint32_t fps = (g_fps_val > 999u) ? 999u : g_fps_val;
	uint32_t fps_col = (fps >= 55u) ? COL_GREEN
	                 : (fps >= 30u) ? scale_gyr_color(55u - fps, 30u)
	                 : COL_RED;

	if (fps >= 100u) {
		cv_printf(&c, 10, 7, fps_col, "%3u", (unsigned)fps);
		cv_draw_str(&c, 36, 7, COL_MUTED, "FPS");
	} else {
		cv_printf(&c, 10, 7, fps_col, "%2u", (unsigned)fps);
		cv_draw_str(&c, 30, 7, COL_MUTED, "FPS");
	}

	uint32_t hh = (g_local_dt.hour   < 24u) ? g_local_dt.hour   : 0u;
	uint32_t mm = (g_local_dt.minute < 60u) ? g_local_dt.minute : 0u;

	if (g_is_12h) {
		char ap      = (hh >= 12u) ? 'p' : 'a';
		uint32_t h12 = (hh >= 12u) ? (hh - 12u) : hh;
		if (h12 == 0u)
			h12 = 12u;
		cv_printf(&c, 96, 7, COL_TEXT, "%2u:%02u%c", (unsigned)h12, (unsigned)mm, ap);
	} else {
		cv_printf(&c, 100, 7, COL_TEXT, "%02u:%02u", (unsigned)hh, (unsigned)mm);
	}

	uint32_t bp = (g_batt_pct > 100u) ? 100u : g_batt_pct;
	uint32_t batt_col = g_batt_charging ? COL_CYAN
	                  : (bp > 50u)      ? COL_GREEN
	                  : (bp > 20u)      ? COL_YELLOW
	                  : COL_RED;

	cv_printf(&c, 178, 7, batt_col, "%3u%%", (unsigned)bp);
	cv_draw_battery_icon(&c, 218, 9, bp, g_batt_charging, batt_col);
	cv_fill_rect(&c, 10, 25, 232, 1, COL_DIVIDER);

	/* row 2: CPU cores 0..3 */
	static const int cpu_x[4] = { 48, 102, 156, 210 };
	cv_draw_str(&c, 10, 31, COL_CYAN, "CPU");

	for (int i = 0; i < 4; i++) {
		uint32_t u = (g_cpu_pct[i] > 100u) ? 100u : g_cpu_pct[i];
		cv_printf(&c, cpu_x[i], 31, scale_gyr_color(u, 100u), "%3u%%", (unsigned)u);
	}

	/* row 3: game main RAM */
	uint32_t ram_max = g_ram_total_mb ? g_ram_total_mb : 1u;
	uint32_t ram_col = scale_gyr_color(g_ram_used_mb, ram_max);
	cv_draw_str(&c, 10, 51, COL_MINT, "RAM");
	cv_printf(&c, 48, 51, COL_TEXT, "%3u/%3uM", (unsigned)g_ram_used_mb, (unsigned)g_ram_total_mb);
	cv_draw_usage_bar(&c, 120, 54, 122, 8, g_ram_used_mb, g_ram_total_mb, ram_col);

	/* row 4: game CDRAM */
	uint32_t cd_max = g_cdram_total_mb ? g_cdram_total_mb : 1u;
	uint32_t cd_col = scale_gyr_color(g_cdram_used_mb, cd_max);
	cv_draw_str(&c, 10, 71, COL_VIOLET, "CDRM");
	cv_printf(&c, 48, 71, COL_TEXT, "%3u/%3uM", (unsigned)g_cdram_used_mb, (unsigned)g_cdram_total_mb);
	cv_draw_usage_bar(&c, 120, 74, 122, 8, g_cdram_used_mb, g_cdram_total_mb, cd_col);

	__sync_synchronize();
	g_hud_front = back;
}

static void render_vol_osd(void)
{
	int back = 1 - g_osd_front;
	Canvas c = { g_osd_buf[back], OSD_W, OSD_H };

	cv_fill_panel(&c, COL_BG, COL_BORDER);
	cv_draw_speaker_icon(&c, 10, 8, g_vol_muted, g_vol_muted ? COL_MUTED : COL_TEXT);

	int max_allowed = g_vol_avls ? VOL_AVLS_MAX : VOL_MAX_STEPS;

	for (int i = 0; i < VOL_MAX_STEPS; i++) {
		uint32_t col;

		if (g_vol_muted)
			col = (i < g_vol_level) ? RGBA(90, 48, 54, 255) : COL_OSD_DIM;
		else if (i < g_vol_level)
			col = (g_vol_avls && i >= VOL_AVLS_MAX - 1) ? COL_VOL_AVLS : COL_VOL_ACTIVE;
		else if (i >= max_allowed)
			col = COL_OSD_LOCKED;
		else
			col = COL_OSD_DIM;

		cv_fill_rect(&c, 34 + i * 5, 9, 3, 12, col);
	}

	if (g_vol_muted) {
		cv_draw_str(&c, 194, 8, COL_RED, "MUTE");
	} else {
		uint32_t num_col = (g_vol_avls && g_vol_level >= VOL_AVLS_MAX) ? COL_VOL_AVLS : COL_TEXT;
		cv_printf(&c, 202, 8, num_col, "%2d", g_vol_level);
	}

	__sync_synchronize();
	g_osd_front = back;
}

static void render_brt_osd(void)
{
	int back = 1 - g_osd_front;
	Canvas c = { g_osd_buf[back], OSD_W, OSD_H };

	cv_fill_panel(&c, COL_BG, COL_BORDER);
	cv_draw_sun_icon(&c, 10, 7, COL_BRT_ACTIVE);

	uint32_t off     = (g_brt_level > (uint32_t)BRT_MIN) ? (g_brt_level - (uint32_t)BRT_MIN) : 0u;
	uint32_t max_off = (g_brt_max   > (uint32_t)BRT_MIN) ? (g_brt_max   - (uint32_t)BRT_MIN) : 0u;
	if (off > (uint32_t)BRT_SPAN)
		off = (uint32_t)BRT_SPAN;
	if (max_off > (uint32_t)BRT_SPAN)
		max_off = (uint32_t)BRT_SPAN;

	int lit     = (int)u32_div(off     * (uint32_t)BRT_SEGMENTS + ((uint32_t)BRT_SPAN >> 1), (uint32_t)BRT_SPAN);
	int max_lit = (int)u32_div(max_off * (uint32_t)BRT_SEGMENTS + ((uint32_t)BRT_SPAN >> 1), (uint32_t)BRT_SPAN);
	uint32_t pct = u32_div(off * 100u + ((uint32_t)BRT_SPAN >> 1), (uint32_t)BRT_SPAN);

	for (int i = 0; i < BRT_SEGMENTS; i++) {
		uint32_t col;

		if (i < lit)
			col = COL_BRT_ACTIVE;
		else if (i >= max_lit)
			col = COL_OSD_LOCKED;
		else
			col = COL_OSD_DIM;

		cv_fill_rect(&c, 34 + i * 9, 9, 7, 12, col);
	}

	cv_printf(&c, 192, 8, COL_TEXT, "%3u%%", (unsigned)pct);

	__sync_synchronize();
	g_osd_front = back;
}

static void render_exit_banner(void)
{
	if (!g_exit_buf)
		return;

	Canvas c = { g_exit_buf, EXIT_W, EXIT_H };
	const uint32_t inner = RGBA(180, 44, 52, 255);

	cv_fill_panel(&c, COL_BG, COL_RED);
	cv_fill_rect(&c, 6,          1,          EXIT_W - 12, 1,           inner);
	cv_fill_rect(&c, 6,          EXIT_H - 2, EXIT_W - 12, 1,           inner);
	cv_fill_rect(&c, 1,          6,          1,           EXIT_H - 12, inner);
	cv_fill_rect(&c, EXIT_W - 2, 6,          1,           EXIT_H - 12, inner);

	const char *msg = "Exiting GameOS...";
	int tx = (EXIT_W - 17 * (GAMEOS_FONT_W * 2)) / 2;
	int ty = (EXIT_H - (GAMEOS_FONT_H * 2)) / 2;

	cv_draw_str_2x(&c, tx + 1, ty + 1, RGBA(48, 12, 16, 255), msg);
	cv_draw_str_2x(&c, tx,     ty,     COL_RED,               msg);
}

/* display hook and framebuffer blitting */

static void blit_rounded_fb(
	SceUID pid,
	const SceDisplayFrameBuf *fb,
	const uint32_t *src,
	int w, int h,
	int dst_x, int dst_y)
{
	if (dst_x < 0 || dst_y < 0 || dst_x + w > (int)fb->width || dst_y + h > (int)fb->height)
		return;

	uint32_t *base = (uint32_t *)fb->base;
	uint32_t pitch = fb->pitch;

	for (int line = 0; line < h; line++) {
		int inset   = corner_inset(line, h);
		int copy_px = w - inset * 2;
		if (copy_px <= 0)
			continue;

		uint32_t       *dst_row = base + (uint32_t)(dst_y + line) * pitch + (uint32_t)(dst_x + inset);
		const uint32_t *src_row = src + line * w + inset;
		SceSize         bytes   = (SceSize)copy_px * sizeof(uint32_t);

		if (pid == PID_CURRENT)
			gameosKernelCopyToUser(dst_row, src_row, bytes);
		else
			gameosKernelCopyToUserProc(pid, dst_row, src_row, bytes);
	}
}

static int is_valid_primary_fb(int head, int index, const SceDisplayFrameBuf *fb)
{
	if (!g_running || head != g_primary_head || index != 0)
		return 0;
	if (!fb || !fb->base || (uintptr_t)fb->base < USER_FB_MIN_ADDR)
		return 0;
	if (fb->pixelformat != SCE_DISPLAY_PIXELFORMAT_A8B8G8R8)
		return 0;
	if (fb->width < FB_MIN_W || fb->height < FB_MIN_H || fb->pitch < fb->width)
		return 0;

	return 1;
}

static void update_fps_counter(void)
{
	uint64_t now = gameosGetSystemTimeWide();

	if (g_fps_last_ts != 0 && now > g_fps_last_ts) {
		uint64_t dt = now - g_fps_last_ts;

		if (dt < FPS_MAX_DT_US) {
			g_fps_accum_us += (uint32_t)dt;
			g_fps_frames++;

			if (g_fps_accum_us >= FPS_WINDOW_US) {
				uint32_t num   = g_fps_frames * 1000000u + (g_fps_accum_us >> 1);
				g_fps_val      = u32_div(num, g_fps_accum_us);
				g_fps_accum_us = 0;
				g_fps_frames   = 0;
			}
		} else {
			g_fps_accum_us = 0;
			g_fps_frames   = 0;
		}
	}

	g_fps_last_ts = now;
}

static void composite_frame(const SceDisplayFrameBuf *fb)
{
	update_fps_counter();

	g_last_fb       = *fb;
	g_last_fb_valid = 1;

	if (g_exiting_visible) {
		if (g_exit_buf) {
			int ex = ((int)fb->width  - EXIT_W) >> 1;
			int ey = ((int)fb->height - EXIT_H) >> 1;
			blit_rounded_fb(PID_CURRENT, fb, g_exit_buf, EXIT_W, EXIT_H, ex, ey);
		}
		return;
	}

	if (g_hud_visible) {
		int f = g_hud_front;
		if (g_hud_buf[f])
			blit_rounded_fb(PID_CURRENT, fb, g_hud_buf[f], HUD_W, HUD_H, HUD_X, HUD_Y);
	}

	if (g_osd_visible) {
		int f = g_osd_front;
		if (g_osd_buf[f]) {
			int ox = ((int)fb->width - OSD_W) >> 1;
			int oy = (fb->width >= OSD_TOP_MIN_W) ? 14 : ((int)fb->height - OSD_H - 12);
			blit_rounded_fb(PID_CURRENT, fb, g_osd_buf[f], OSD_W, OSD_H, ox, oy);
		}
	}
}

static int display_set_fb_hook(int head, int index, const SceDisplayFrameBuf *pParam, int sync)
{
	if (is_valid_primary_fb(head, index, pParam))
		composite_frame(pParam);

	return TAI_CONTINUE(int, g_disp_hook_ref, head, index, pParam, sync);
}

/* metrics sampling and volume control */

static void sample_cpu_usage(uint64_t now)
{
	GameosKernelSystemInfo si;
	memset(&si, 0, sizeof(si));
	si.size = sizeof(si);

	if (gameosGetSystemInfo(&si) != 0)
		return;

	if (g_cpu_prev_ts != 0 && now > g_cpu_prev_ts) {
		uint64_t dt64 = now - g_cpu_prev_ts;

		if (dt64 >= CPU_MIN_DT_US && dt64 < CPU_MAX_DT_US) {
			uint32_t dt = (uint32_t)dt64;

			for (int i = 0; i < 4; i++) {
				uint64_t cur      = si.cpuInfo[i].idleClock;
				uint64_t prev     = g_cpu_prev_idle[i];
				uint32_t di       = (cur >= prev) ? (uint32_t)(cur - prev) : 0u;
				if (di > dt)
					di = dt;
				uint32_t idle_pct = u32_div(di * 100u + (dt >> 1), dt);
				g_cpu_pct[i]      = (idle_pct <= 100u) ? (100u - idle_pct) : 0u;
			}
		}
	}

	g_cpu_prev_ts = now;
	for (int i = 0; i < 4; i++)
		g_cpu_prev_idle[i] = si.cpuInfo[i].idleClock;
}

static SceUID   g_game_budget_uid = GAMEOS_BUDGET_GAME;

void gameos_overlay_set_game_budget(SceUID budget_uid)
{
	if (budget_uid > 0)
		g_game_budget_uid = budget_uid;
}

static void sample_budget_usage(void)
{
	GameosBudgetInfo bi;
	memset(&bi, 0, sizeof(bi));
	bi.size = sizeof(bi);

	if (gameosGetBudgetInfo(g_game_budget_uid, &bi) != 0)
		return;

	uint32_t m_tot  = bi.part[GAMEOS_BUDGET_PART_MAIN].psize;
	uint32_t m_free = bi.part[GAMEOS_BUDGET_PART_MAIN].freeSize;
	if (m_tot > 0) {
		uint32_t m_used = (m_tot >= m_free) ? (m_tot - m_free) : 0u;
		g_ram_total_mb  = (m_tot  + HALF_MIB) >> 20;
		g_ram_used_mb   = (m_used + HALF_MIB) >> 20;
	}

	uint32_t c_tot  = bi.part[GAMEOS_BUDGET_PART_CDRAM].psize;
	uint32_t c_free = bi.part[GAMEOS_BUDGET_PART_CDRAM].freeSize;
	if (c_tot > 0) {
		uint32_t c_used  = (c_tot >= c_free) ? (c_tot - c_free) : 0u;
		g_cdram_total_mb = (c_tot  + HALF_MIB) >> 20;
		g_cdram_used_mb  = (c_used + HALF_MIB) >> 20;
	}
}

static void poll_metrics(uint64_t now)
{
	if (g_fps_last_ts != 0 && now > g_fps_last_ts + FPS_DECAY_US)
		g_fps_val = 0;

	sample_cpu_usage(now);

	int pct = gameosPowerGetBatteryLifePercent();
	if (pct >= 0 && pct <= 100)
		g_batt_pct = (uint32_t)pct;

	g_batt_charging = (gameosPowerIsBatteryCharging() > 0) ? 1 : 0;

	gameosRtcGetCurrentClockLocalTime(&g_local_dt);
	sample_budget_usage();
}

static void apply_volume_step(int delta, uint64_t now)
{
	int max_vol = g_vol_avls ? VOL_AVLS_MAX : VOL_MAX_STEPS;
	int nv      = g_vol_level + delta;

	if (nv < 0)
		nv = 0;
	if (nv > max_vol)
		nv = max_vol;

	g_vol_level = nv;
	g_vol_muted = 0;
	g_vol_dirty = 1;

	if (g_av_set_vol)
		g_av_set_vol(g_vol_level);

	render_vol_osd();
	g_osd_until   = now + OSD_TIMEOUT_US;
	g_osd_visible = 1;
}

static void toggle_volume_mute(uint64_t now)
{
	g_vol_muted = !g_vol_muted;

	if (g_vol_muted) {
		if (g_av_mute_on)
			g_av_mute_on();
	} else {
		if (g_av_set_vol)
			g_av_set_vol(g_vol_level);
	}

	render_vol_osd();
	g_osd_until   = now + OSD_TIMEOUT_US;
	g_osd_visible = 1;
}

static uint32_t query_max_brightness(void)
{
	uint32_t max_brt = gameosPowerGetDisplayMaxBrightness();
	if (max_brt < (uint32_t)BRT_MIN || max_brt > (uint32_t)BRT_MAX_DEFAULT)
		return (uint32_t)BRT_MAX_DEFAULT;

	return max_brt;
}

static void apply_brightness_step(int dir, uint64_t now)
{
	uint32_t max_brt = query_max_brightness();
	g_brt_max = max_brt;

	int32_t next = (int32_t)g_brt_level + dir * (int32_t)BRT_KEY_STEP;

	if (dir < 0 && next < (int32_t)(BRT_MIN + BRT_SNAP_MARGIN))
		next = (int32_t)BRT_MIN;
	else if (dir > 0 && next > (int32_t)max_brt - (int32_t)BRT_SNAP_MARGIN)
		next = (int32_t)max_brt;

	if (next < (int32_t)BRT_MIN)
		next = (int32_t)BRT_MIN;
	if (next > (int32_t)max_brt)
		next = (int32_t)max_brt;

	g_brt_level = (uint32_t)next;
	g_brt_dirty = 1;

	if (g_av_set_brightness)
		g_av_set_brightness(g_brt_level);

	render_brt_osd();
	g_osd_until   = now + OSD_TIMEOUT_US;
	g_osd_visible = 1;
}

static void handle_brightness_buttons(uint32_t btn, uint64_t now, BrtInputState *bs)
{
	int dir = BRT_INPUT_NONE;

	if ((btn & SCE_CTRL_SELECT) != 0) {
		int left  = (btn & SCE_CTRL_LEFT)  != 0;
		int right = (btn & SCE_CTRL_RIGHT) != 0;

		if (right && !left)
			dir = BRT_INPUT_UP;
		else if (left && !right)
			dir = BRT_INPUT_DOWN;
	}

	if (dir != bs->dir) {
		bs->dir = dir;
		if (dir != BRT_INPUT_NONE) {
			apply_brightness_step(dir, now);
			bs->next_repeat = now + BRT_REPEAT_DELAY_US;
		}
		return;
	}

	if (dir != BRT_INPUT_NONE && now >= bs->next_repeat) {
		apply_brightness_step(dir, now);
		bs->next_repeat = now + BRT_REPEAT_RATE_US;
	}
}

static void flush_dirty_settings(void)
{
	if (g_vol_dirty) {
		g_vol_dirty = 0;
		if (g_av_write_reg_vol)
			g_av_write_reg_vol(g_vol_level);
	}

	if (g_brt_dirty) {
		g_brt_dirty = 0;
		gameosRegMgrSetKeyInt("/CONFIG/DISPLAY", "brightness", (int)g_brt_level);
	}
}

static void handle_volume_buttons(uint32_t btn, uint64_t now, VolInputState *vs)
{
	int up  = (btn & SCE_CTRL_VOLUP)   != 0;
	int dn  = (btn & SCE_CTRL_VOLDOWN) != 0;
	int dir = (up && dn) ? VOL_INPUT_BOTH
	        : up         ? VOL_INPUT_UP
	        : dn         ? VOL_INPUT_DOWN
	        : VOL_INPUT_NONE;

	if (dir != vs->dir) {
		vs->dir        = dir;
		vs->hold_start = now;
		vs->mute_fired = 0;

		if (dir == VOL_INPUT_UP || dir == VOL_INPUT_DOWN) {
			apply_volume_step(dir, now);
			vs->next_repeat = now + VOL_REPEAT_DELAY_US;
		}
		return;
	}

	if (dir == VOL_INPUT_BOTH) {
		if (!vs->mute_fired && (now - vs->hold_start) >= VOL_MUTE_HOLD_US) {
			vs->mute_fired = 1;
			toggle_volume_mute(now);
		}
		return;
	}

	if ((dir == VOL_INPUT_UP || dir == VOL_INPUT_DOWN) && now >= vs->next_repeat) {
		apply_volume_step(dir, now);
		vs->next_repeat = now + VOL_REPEAT_RATE_US;
	}
}

static int overlay_thread(SceSize args, void *argp)
{
	(void)args;
	(void)argp;

	uint32_t      prev_buttons    = 0;
	uint64_t      last_metrics_ts = 0;
	VolInputState vol_in          = {0};
	BrtInputState brt_in          = {0};

	while (g_running) {
		uint64_t now = gameosGetSystemTimeWide();

		SceCtrlData pad;
		memset(&pad, 0, sizeof(pad));

		if (gameosCtrlPeekBufferPositive(0, &pad, 1) > 0) {
			uint32_t btn   = pad.buttons;
			uint32_t newly = btn & ~prev_buttons;

			if ((btn & SCE_CTRL_SELECT) && (newly & SCE_CTRL_UP)) {
				g_hud_visible = !g_hud_visible;
				if (g_hud_visible) {
					poll_metrics(now);
					render_hud();
					last_metrics_ts = now;
				}
			}

			handle_volume_buttons(btn, now, &vol_in);
			handle_brightness_buttons(btn, now, &brt_in);
			prev_buttons = btn;
		}

		if (g_osd_visible && now >= g_osd_until) {
			g_osd_visible = 0;
			flush_dirty_settings();
		}

		if (g_hud_visible && (now - last_metrics_ts) >= METRICS_INTERVAL_US) {
			poll_metrics(now);
			render_hud();
			last_metrics_ts = now;
		}

		ksceKernelDelayThread(POLL_INTERVAL_US);
	}

	return 0;
}

/* lifecycle */

static uintptr_t find_avconfig_seg0(void)
{
	SceUID modids[MAX_KERNEL_MODS];
	SceSize num = MAX_KERNEL_MODS;

	if (gameosGetModuleList(SCE_KERNEL_PROCESS_ID, MODLIST_ALL, 1, modids, &num) < 0)
		return 0;

	for (SceSize i = 0; i < num; i++) {
		SceKernelModuleInfo info;
		memset(&info, 0, sizeof(info));
		info.size = sizeof(info);

		if (gameosGetModuleInfo(SCE_KERNEL_PROCESS_ID, modids[i], &info) != 0)
			continue;
		if (strcmp(info.module_name, "SceAVConfig") == 0)
			return (uintptr_t)info.segments[0].vaddr;
	}

	return 0;
}

static void load_sound_settings(GameosOverlayLog *lg)
{
	int reg_vol = VOL_DEFAULT;
	if (gameosRegMgrGetKeyInt("/CONFIG/SOUND", "main_volume", &reg_vol) == 0 &&
	    reg_vol >= 0 && reg_vol <= VOL_MAX_STEPS)
		g_vol_level = reg_vol;
	else
		g_vol_level = VOL_DEFAULT;

	int reg_avls = 0;
	if (gameosRegMgrGetKeyInt("/CONFIG/SOUND", "avls", &reg_avls) == 0 && reg_avls == 1) {
		g_vol_avls = 1;
		if (g_vol_level > VOL_AVLS_MAX)
			g_vol_level = VOL_AVLS_MAX;
	} else {
		g_vol_avls = 0;
	}

	lg->init_vol     = g_vol_level;
	lg->avls_enabled = g_vol_avls;
}

static void load_display_settings(GameosOverlayLog *lg)
{
	uint32_t max_brt = query_max_brightness();
	g_brt_max = max_brt;

	int reg_brt = 0;
	if (gameosRegMgrGetKeyInt("/CONFIG/DISPLAY", "brightness", &reg_brt) == 0 && reg_brt >= 0) {
		uint32_t val = (uint32_t)reg_brt;
		if (val <= (uint32_t)BRT_LEGACY_MAX)
			val = u32_div(val << 16, (uint32_t)BRT_LEGACY_MAX);
		if (val < (uint32_t)BRT_MIN)
			val = (uint32_t)BRT_MIN;
		if (val > max_brt)
			val = max_brt;
		g_brt_level = val;
	} else {
		g_brt_level = max_brt;
	}

	lg->init_brt = g_brt_level;
	lg->max_brt  = g_brt_max;
}

static void init_avconfig(GameosOverlayLog *lg)
{
	uintptr_t av_seg0 = find_avconfig_seg0();
	if (av_seg0 == 0)
		return;

	lg->avconfig_found  = 1;
	g_av_display_on     = (avcfg_display_on_fn)    (av_seg0 + GAMEOS_AVCONFIG_DISPLAY_ON_OFF);
	g_av_set_brightness = (avcfg_set_brightness_fn)(av_seg0 + GAMEOS_AVCONFIG_SET_BRIGHTNESS_OFF);
	g_av_set_vol        = (avcfg_set_vol_fn)       (av_seg0 + GAMEOS_AVCONFIG_SET_SYSTEM_VOL_OFF);
	g_av_mute_on        = (avcfg_mute_on_fn)       (av_seg0 + GAMEOS_AVCONFIG_MUTE_ON_OFF);
	g_av_write_reg_vol  = (avcfg_write_reg_vol_fn) (av_seg0 + GAMEOS_AVCONFIG_WRITE_REG_VOL_OFF);

	lg->avconfig_display_on_ret = g_av_display_on();
}

static void alloc_overlay_buffers(GameosOverlayLog *lg)
{
	g_buf_uid   = gameosKernelAllocMemBlock("SceGameOSOverlay", KMEM_TYPE_RW, TOTAL_BUF_ALLOC, NULL);
	lg->buf_uid = g_buf_uid;
	if (g_buf_uid < 0)
		return;

	void *base = NULL;
	if (gameosKernelGetMemBlockBase(g_buf_uid, &base) != 0 || !base)
		return;

	uint32_t *p = (uint32_t *)base;
	memset(p, 0, TOTAL_BUF_ALLOC);

	g_hud_buf[0] = p;
	g_hud_buf[1] = p + HUD_PIXELS;
	g_osd_buf[0] = p + HUD_PIXELS * 2;
	g_osd_buf[1] = p + HUD_PIXELS * 2 + OSD_PIXELS;
	g_exit_buf   = p + HUD_PIXELS * 2 + OSD_PIXELS * 2;
}

int gameos_overlay_start(int is_12h_clock, GameosOverlayLog *out_log)
{
	GameosOverlayLog lg;
	memset(&lg, 0, sizeof(lg));
	lg.avconfig_display_on_ret = INVALID_UID;
	lg.display_hook_uid        = INVALID_UID;
	lg.buf_uid                 = INVALID_UID;
	lg.thread_uid              = INVALID_UID;

	g_is_12h = is_12h_clock ? 1 : 0;

	load_sound_settings(&lg);
	load_display_settings(&lg);
	init_avconfig(&lg);
	alloc_overlay_buffers(&lg);

	g_primary_head  = gameosDisplayGetPrimaryHead();
	if (g_primary_head < 0)
		g_primary_head = 0;
	lg.primary_head = g_primary_head;

	poll_metrics(gameosGetSystemTimeWide());
	if (g_hud_buf[0]) {
		render_hud();
		render_vol_osd();
		render_exit_banner();
	}

	g_exiting_visible = 0;
	g_last_fb_valid   = 0;
	g_running         = 1;

	g_disp_hook = taiHookFunctionExportForKernel(
		KERNEL_PID,
		&g_disp_hook_ref,
		"SceDisplay",
		NID_LIB_DISPLAY_DRIVER,
		NID_DISPLAY_SET_FB_INT,
		display_set_fb_hook);
	lg.display_hook_uid = g_disp_hook;

	g_thread_uid = ksceKernelCreateThread(
		"SceGameOSOverlay", overlay_thread, OVERLAY_PRIO, OVERLAY_STACK, 0, 0, NULL);
	lg.thread_uid = g_thread_uid;
	if (g_thread_uid >= 0)
		ksceKernelStartThread(g_thread_uid, 0, NULL);

	if (out_log)
		*out_log = lg;

	return 0;
}

void gameos_overlay_show_exiting(SceUID app_pid)
{
	if (!g_exit_buf)
		return;

	g_hud_visible = 0;
	g_osd_visible = 0;
	__sync_synchronize();
	g_exiting_visible = 1;
	__sync_synchronize();

	/* paint immediately in case the running app is idle/static */
	if (app_pid <= 0 || !g_last_fb_valid || !g_last_fb.base)
		return;

	SceDisplayFrameBuf fb = g_last_fb;
	int ex = ((int)fb.width  - EXIT_W) >> 1;
	int ey = ((int)fb.height - EXIT_H) >> 1;
	blit_rounded_fb(app_pid, &fb, g_exit_buf, EXIT_W, EXIT_H, ex, ey);
}

void gameos_overlay_stop(void)
{
	g_hud_visible     = 0;
	g_osd_visible     = 0;
	g_exiting_visible = 0;
	g_running         = 0;

	if (g_thread_uid >= 0) {
		ksceKernelWaitThreadEnd(g_thread_uid, NULL, NULL);
		ksceKernelDeleteThread(g_thread_uid);
		g_thread_uid = INVALID_UID;
	}

	if (g_disp_hook >= 0) {
		taiHookReleaseForKernel(g_disp_hook, g_disp_hook_ref);
		g_disp_hook     = INVALID_UID;
		g_disp_hook_ref = 0;
	}

	flush_dirty_settings();

	if (g_buf_uid >= 0) {
		gameosKernelFreeMemBlock(g_buf_uid);
		g_buf_uid    = INVALID_UID;
		g_hud_buf[0] = g_hud_buf[1] = NULL;
		g_osd_buf[0] = g_osd_buf[1] = NULL;
		g_exit_buf   = NULL;
	}
}

int gameos_overlay_get_last_fb(SceDisplayFrameBuf *out_fb, int *out_primary_head)
{
	if (out_primary_head)
		*out_primary_head = g_primary_head;

	if (!g_last_fb_valid || !g_last_fb.base)
		return 0;

	if (out_fb)
		*out_fb = g_last_fb;

	return 1;
}

const uint8_t *gameos_overlay_font_glyph(char ch)
{
	if (ch < GAMEOS_FONT_FIRST || ch > GAMEOS_FONT_LAST)
		ch = ' ';

	return g_font_ter_u14b[(unsigned)(ch - GAMEOS_FONT_FIRST)];
}
