// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * GameOS Manager installed application scanner
 *
 * Copyright (C) 2026 shoui520
 */

#include "app_scanner.h"

#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <paf/std/stdio.h>
#include <paf/std/stdlib.h>
#include <paf/std/string.h>

enum {
	SFO_OK            =  0,
	SFO_ERR_OPEN      = -1,
	SFO_ERR_TOO_SMALL = -2,
	SFO_ERR_BAD_MAGIC = -3,
	SFO_ERR_BAD_HDR   = -4,
	SFO_ERR_NO_FIELDS = -5,
};

enum {
	SFO_BUF_MAX         = 8192,
	SFO_HDR_SIZE        = 0x14,
	SFO_ENTRY_SIZE      = 0x10,
	SFO_MAX_ENTRIES     = 256,

	SFO_OFF_KEY_TBL     = 0x08,
	SFO_OFF_DATA_TBL    = 0x0C,
	SFO_OFF_COUNT       = 0x10,

	SFO_ENT_OFF_KEY     = 0x00,
	SFO_ENT_OFF_FMT     = 0x02,
	SFO_ENT_OFF_LEN     = 0x04,
	SFO_ENT_OFF_MAXLEN  = 0x08,
	SFO_ENT_OFF_DATA    = 0x0C,

	SFO_FMT_UTF8_RAW    = 0x0004,
	SFO_FMT_UTF8        = 0x0204,
};

static uint16_t rd16(const uint8_t *p)
{
	return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd32(const uint8_t *p)
{
	return (uint32_t)p[0]        | ((uint32_t)p[1] << 8) |
	      ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int ascii_tolower(int c)
{
	return (c >= 'A' && c <= 'Z') ? (c + ('a' - 'A')) : c;
}

static int ascii_strcasecmp(const char *a, const char *b)
{
	while (*a && *b) {
		int ca = ascii_tolower((unsigned char)*a++);
		int cb = ascii_tolower((unsigned char)*b++);
		if (ca != cb)
			return ca - cb;
	}

	return ascii_tolower((unsigned char)*a) - ascii_tolower((unsigned char)*b);
}

static int file_exists(const char *path)
{
	SceIoStat st;
	return sceIoGetstat(path, &st) >= 0;
}

static void sanitize_title(char *dst, size_t dst_sz, const char *src, size_t src_len)
{
	size_t out     = 0;
	int prev_space = 1;

	for (size_t i = 0; i < src_len && src[i] != '\0' && out + 1 < dst_sz; i++) {
		unsigned char c = (unsigned char)src[i];

		if (c == '\r' || c == '\n' || c == '\t' || c == ' ') {
			if (!prev_space) {
				dst[out++] = ' ';
				prev_space = 1;
			}
			continue;
		}

		if (c < 0x20u)
			continue;

		prev_space = 0;
		dst[out++] = (char)c;
	}

	while (out > 0 && dst[out - 1] == ' ')
		out--;
	dst[out] = '\0';
}

static int is_psp_or_ps1_title_id(const char *tid)
{
	static const char *const prefixes[] = {
		"ULJM", "ULJS", "ULUS", "ULES", "ULKS", "ULAS",
		"UCJM", "UCJS", "UCUS", "UCES", "UCKS", "UCAS",
		"NPJH", "NPJG", "NPJJ", "NPJI",
		"NPUH", "NPUG", "NPUJ",
		"NPEH", "NPEG", "NPEJ",
		"NPHH", "NPKH",
		"SLPS", "SLPM", "SCPS", "SLUS", "SCUS", "SLES", "SCES",
	};

	if (sce_paf_strncmp(tid, "PSPEMU", 6) == 0)
		return 1;
	if (sce_paf_strcmp(tid, "ADRBUBMAN") == 0)
		return 1;

	for (size_t i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++) {
		if (sce_paf_strncmp(tid, prefixes[i], 4) == 0)
			return 1;
	}

	return 0;
}

static int is_retail_pfs_app(const char *tid)
{
	char path[128];
	sce_paf_snprintf(path, sizeof(path), "ux0:app/%s/sce_pfs", tid);
	return file_exists(path);
}

static int is_adrbubblebooter_app(const char *tid)
{
	static const char *const markers[] = {
		"ux0:app/%s/data/boot.bin",
		"ux0:app/%s/menucolor.bin",
		"ux0:app/%s/adrbblbooter.suprx",
	};

	char path[128];
	for (size_t i = 0; i < sizeof(markers) / sizeof(markers[0]); i++) {
		sce_paf_snprintf(path, sizeof(path), markers[i], tid);
		if (file_exists(path))
			return 1;
	}

	return 0;
}

/* parse PSF (param.sfo) for TITLE (fallback STITLE) and CATEGORY */
static int read_sfo_info(
	const char *sfo_path,
	char *out_title, size_t title_sz,
	char *out_cat, size_t cat_sz)
{
	out_title[0] = '\0';
	out_cat[0]   = '\0';

	SceUID fd = sceIoOpen(sfo_path, SCE_O_RDONLY, 0);
	if (fd < 0)
		return SFO_ERR_OPEN;

	uint8_t buf[SFO_BUF_MAX];
	int n = sceIoRead(fd, buf, sizeof(buf));
	sceIoClose(fd);
	if (n < SFO_HDR_SIZE)
		return SFO_ERR_TOO_SMALL;

	if (buf[0] != 0x00 || buf[1] != 'P' || buf[2] != 'S' || buf[3] != 'F')
		return SFO_ERR_BAD_MAGIC;

	uint32_t key_tbl  = rd32(buf + SFO_OFF_KEY_TBL);
	uint32_t data_tbl = rd32(buf + SFO_OFF_DATA_TBL);
	uint32_t count    = rd32(buf + SFO_OFF_COUNT);
	if (count > SFO_MAX_ENTRIES || key_tbl >= (uint32_t)n || data_tbl >= (uint32_t)n)
		return SFO_ERR_BAD_HDR;

	char fallback_stitle[160];
	fallback_stitle[0] = '\0';

	for (uint32_t i = 0; i < count; i++) {
		uint32_t off = SFO_HDR_SIZE + i * SFO_ENTRY_SIZE;
		if (off + SFO_ENTRY_SIZE > (uint32_t)n)
			break;

		uint16_t key_off  = rd16(buf + off + SFO_ENT_OFF_KEY);
		uint16_t fmt      = rd16(buf + off + SFO_ENT_OFF_FMT);
		uint32_t data_len = rd32(buf + off + SFO_ENT_OFF_LEN);
		uint32_t max_len  = rd32(buf + off + SFO_ENT_OFF_MAXLEN);
		uint32_t data_off = rd32(buf + off + SFO_ENT_OFF_DATA);

		if (fmt != SFO_FMT_UTF8 && fmt != SFO_FMT_UTF8_RAW)
			continue;

		uint32_t kpos = key_tbl  + key_off;
		uint32_t dpos = data_tbl + data_off;
		if (kpos >= (uint32_t)n || dpos >= (uint32_t)n)
			continue;

		uint32_t klen = 0;
		while (kpos + klen < (uint32_t)n && buf[kpos + klen] != '\0')
			klen++;
		if (kpos + klen >= (uint32_t)n)
			continue;

		const char *key = (const char *)(buf + kpos);
		const char *val = (const char *)(buf + dpos);
		uint32_t avail  = (uint32_t)n - dpos;
		uint32_t bound  = (max_len >= data_len && max_len > 0) ? max_len : data_len;
		uint32_t slen   = (bound < avail) ? bound : avail;

		if (sce_paf_strcmp(key, "TITLE") == 0 && out_title[0] == '\0')
			sanitize_title(out_title, title_sz, val, slen);
		else if (sce_paf_strcmp(key, "STITLE") == 0 && fallback_stitle[0] == '\0')
			sanitize_title(fallback_stitle, sizeof(fallback_stitle), val, slen);
		else if (sce_paf_strcmp(key, "CATEGORY") == 0 && out_cat[0] == '\0')
			sanitize_title(out_cat, cat_sz, val, slen);
	}

	if (out_title[0] == '\0' && fallback_stitle[0] != '\0')
		sce_paf_snprintf(out_title, title_sz, "%s", fallback_stitle);

	return (out_title[0] != '\0' || out_cat[0] != '\0') ? SFO_OK : SFO_ERR_NO_FIELDS;
}

static void resolve_sfo_info(
	const char *tid,
	char *out_title, size_t title_sz,
	char *out_cat, size_t cat_sz)
{
	static const char *const candidates[] = {
		"ux0:app/%s/sce_sys/param.sfo",
		"ux0:appmeta/%s/param.sfo",
		"ur0:appmeta/%s/param.sfo",
	};

	char path[128];
	for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
		sce_paf_snprintf(path, sizeof(path), candidates[i], tid);
		if (read_sfo_info(path, out_title, title_sz, out_cat, cat_sz) == SFO_OK)
			return;
	}
}

static void resolve_icon_path(const char *tid, char *out_path, size_t out_sz)
{
	/* prefer decrypted appmeta icons over PFS-encrypted app/sce_sys */
	static const char *const candidates[] = {
		"ux0:appmeta/%s/icon0.png",
		"ur0:appmeta/%s/icon0.png",
		"ux0:app/%s/sce_sys/icon0.png",
	};

	char path[128];
	for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
		sce_paf_snprintf(path, sizeof(path), candidates[i], tid);
		if (file_exists(path)) {
			sce_paf_snprintf(out_path, out_sz, "%s", path);
			return;
		}
	}
}

static int is_native_vita_category(const char *cat)
{
	if (cat[0] == '\0')
		return 1;

	return sce_paf_strcmp(cat, "gd")  == 0 ||
	       sce_paf_strcmp(cat, "gda") == 0 ||
	       sce_paf_strcmp(cat, "gdc") == 0;
}

static int cmp_app_title_id(const void *a, const void *b)
{
	const GameosAppEntry *ea = (const GameosAppEntry *)a;
	const GameosAppEntry *eb = (const GameosAppEntry *)b;

	return ascii_strcasecmp(ea->title_id, eb->title_id);
}

int gameos_enumerate_app_dirs(GameosAppEntry *out_apps, int max_apps)
{
	if (!out_apps || max_apps <= 0)
		return 0;

	SceUID dir = sceIoDopen("ux0:app");
	if (dir < 0)
		return 0;

	int count = 0;
	SceIoDirent ent;

	while (count < max_apps) {
		sce_paf_memset(&ent, 0, sizeof(ent));
		if (sceIoDread(dir, &ent) <= 0)
			break;

		if (ent.d_name[0] == '.')
			continue;
		if (!SCE_S_ISDIR(ent.d_stat.st_mode))
			continue;
		if (sce_paf_strcmp(ent.d_name, "GMOS00000") == 0)
			continue;
		if (is_psp_or_ps1_title_id(ent.d_name))
			continue;
		if (is_retail_pfs_app(ent.d_name))
			continue;

		GameosAppEntry &item = out_apps[count++];
		sce_paf_memset(&item, 0, sizeof(item));
		sce_paf_snprintf(item.title_id,   sizeof(item.title_id),   "%.15s", ent.d_name);
		sce_paf_snprintf(item.title_utf8, sizeof(item.title_utf8), "%s", item.title_id);
		sce_paf_snprintf(item.eboot_path, sizeof(item.eboot_path), "ux0:app/%s/eboot.bin", item.title_id);
		item.is_valid = 1;
	}

	sceIoDclose(dir);

	if (count > 1)
		sce_paf_qsort(out_apps, (size_t)count, sizeof(GameosAppEntry), cmp_app_title_id);

	return count;
}

int gameos_resolve_app_meta(GameosAppEntry *entry)
{
	if (!entry || entry->title_id[0] == '\0')
		return 0;

	if (is_retail_pfs_app(entry->title_id) ||
	    is_adrbubblebooter_app(entry->title_id) ||
	    !file_exists(entry->eboot_path)) {
		entry->is_valid = 0;
		return 0;
	}

	char title[160];
	char category[16];
	title[0]    = '\0';
	category[0] = '\0';

	resolve_sfo_info(entry->title_id, title, sizeof(title), category, sizeof(category));

	if (!is_native_vita_category(category)) {
		entry->is_valid = 0;
		return 0;
	}

	if (title[0] != '\0')
		sce_paf_snprintf(entry->title_utf8, sizeof(entry->title_utf8), "%s", title);

	resolve_icon_path(entry->title_id, entry->icon_path, sizeof(entry->icon_path));
	entry->is_valid = 1;
	return 1;
}
