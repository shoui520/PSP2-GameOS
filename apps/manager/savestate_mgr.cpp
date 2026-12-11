// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * GameOS Manager save-state enumeration, savedata restore, and load trigger
 *
 * Copyright (C) 2026 shoui520
 */

#include "savestate_mgr.h"

#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <paf/std/stdio.h>
#include <paf/std/stdlib.h>
#include <paf/std/string.h>

#define ARM_MOVW_R12_MASK		0x0FF0F000u
#define ARM_MOVW_R12_OPCODE		0x0300C000u

static int is_stub_fn_linked(const void *fn)
{
	const uint32_t *insns = (const uint32_t *)((uintptr_t)fn & ~1u);
	return (insns[0] & ARM_MOVW_R12_MASK) == ARM_MOVW_R12_OPCODE;
}

static int file_exists_nonempty(const char *path, SceOff *out_size)
{
	SceIoStat st;
	if (sceIoGetstat(path, &st) < 0)
		return 0;

	if (out_size)
		*out_size = st.st_size;

	return (st.st_size > 0) ? 1 : 0;
}

static void resolve_game_icon_path(const char *title_id, char *out, size_t out_sz)
{
	out[0] = '\0';

	char probe[160];
	sce_paf_snprintf(probe, sizeof(probe), "ur0:appmeta/%s/icon0.png", title_id);
	if (file_exists_nonempty(probe, NULL)) {
		sce_paf_snprintf(out, out_sz, "%s", probe);
		return;
	}

	sce_paf_snprintf(probe, sizeof(probe), "ux0:app/%s/sce_sys/icon0.png", title_id);
	if (file_exists_nonempty(probe, NULL))
		sce_paf_snprintf(out, out_sz, "%s", probe);
}

static uint64_t meta_sort_key(const GameosStateMeta *m)
{
	return ((uint64_t)m->year   << 40) |
	       ((uint64_t)m->month  << 32) |
	       ((uint64_t)m->day    << 24) |
	       ((uint64_t)m->hour   << 16) |
	       ((uint64_t)m->minute <<  8) |
	       ((uint64_t)m->second);
}

int gameos_scan_savestates(GameosSaveStateItem *out, int max_items)
{
	if (!out || max_items <= 0)
		return 0;

	SceUID root_fd = sceIoDopen(GAMEOS_SS_ROOT_DIR);
	if (root_fd < 0)
		return 0;

	int count = 0;
	SceIoDirent dent;

	for (;;) {
		sce_paf_memset(&dent, 0, sizeof(dent));
		if (sceIoDread(root_fd, &dent) <= 0)
			break;

		if (!SCE_S_ISDIR(dent.d_stat.st_mode))
			continue;

		if (dent.d_name[0] == '.')
			continue;

		for (uint32_t slot = 1u; slot <= GAMEOS_SS_MAX_SLOTS && count < max_items; slot++) {
			GameosSaveStateItem item;
			sce_paf_memset(&item, 0, sizeof(item));

			sce_paf_snprintf(item.meta_path, sizeof(item.meta_path),
			                 "%s/%s/slot%u.meta", GAMEOS_SS_ROOT_DIR, dent.d_name, (unsigned)slot);
			sce_paf_snprintf(item.gsv_path,  sizeof(item.gsv_path),
			                 "%s/%s/slot%u.gsv",  GAMEOS_SS_ROOT_DIR, dent.d_name, (unsigned)slot);
			sce_paf_snprintf(item.rel_path,  sizeof(item.rel_path),
			                 "gameos/savestates/%s/slot%u.gsv", dent.d_name, (unsigned)slot);
			sce_paf_snprintf(item.sav_path,  sizeof(item.sav_path),
			                 "%s/%s/slot%u.sav",  GAMEOS_SS_ROOT_DIR, dent.d_name, (unsigned)slot);
			sce_paf_snprintf(item.save_dir,  sizeof(item.save_dir),
			                 "%s/%s/slot%u_save", GAMEOS_SS_ROOT_DIR, dent.d_name, (unsigned)slot);

			SceUID mfd = sceIoOpen(item.meta_path, SCE_O_RDONLY, 0);
			if (mfd < 0)
				continue;

			int rd = sceIoRead(mfd, &item.meta, sizeof(item.meta));
			sceIoClose(mfd);

			if (rd != (int)sizeof(item.meta))
				continue;

			if (item.meta.magic != GAMEOS_SS_META_MAGIC ||
			    item.meta.version != GAMEOS_SS_FORMAT_VERSION ||
			    item.meta.valid == 0u)
				continue;

			SceOff gsv_size = 0;
			if (!file_exists_nonempty(item.gsv_path, &gsv_size) ||
			    gsv_size < (SceOff)GAMEOS_SS_PREFIX_BYTES)
				continue;

			item.meta.title_id[sizeof(item.meta.title_id) - 1u]       = '\0';
			item.meta.savedata_id[sizeof(item.meta.savedata_id) - 1u] = '\0';
			item.meta.title_name[sizeof(item.meta.title_name) - 1u]   = '\0';
			if (item.meta.title_name[0] == '\0')
				sce_paf_snprintf(item.meta.title_name, sizeof(item.meta.title_name), "%s", dent.d_name);
			if (item.meta.state_bytes == 0u)
				item.meta.state_bytes = (uint32_t)gsv_size;

			resolve_game_icon_path(item.meta.title_id, item.icon_path, sizeof(item.icon_path));
			out[count++] = item;
		}
	}

	sceIoDclose(root_fd);

	/* Insertion sort newest-first */
	for (int i = 1; i < count; i++) {
		GameosSaveStateItem key = out[i];
		uint64_t key_ts = meta_sort_key(&key.meta);
		int j = i - 1;

		while (j >= 0 && meta_sort_key(&out[j].meta) < key_ts) {
			out[j + 1] = out[j];
			j--;
		}
		out[j + 1] = key;
	}

	return count;
}

static void remove_dir_tree(const char *path)
{
	SceUID dfd = sceIoDopen(path);
	if (dfd < 0)
		return;

	SceIoDirent dent;
	for (;;) {
		sce_paf_memset(&dent, 0, sizeof(dent));
		if (sceIoDread(dfd, &dent) <= 0)
			break;

		if (dent.d_name[0] == '.' &&
		    (dent.d_name[1] == '\0' || (dent.d_name[1] == '.' && dent.d_name[2] == '\0')))
			continue;

		char child[256];
		sce_paf_snprintf(child, sizeof(child), "%s/%s", path, dent.d_name);

		if (SCE_S_ISDIR(dent.d_stat.st_mode))
			remove_dir_tree(child);
		else
			sceIoRemove(child);
	}

	sceIoDclose(dfd);
	sceIoRmdir(path);
}

static const char *restore_err_reason(int ret)
{
	switch (ret) {
	case GAMEOS_SS_ERR_BAD_MAGIC:       return "invalid archive header";
	case GAMEOS_SS_ERR_BAD_VERSION:     return "unsupported archive version";
	case GAMEOS_SS_ERR_BAD_CRC:         return "checksum mismatch";
	case GAMEOS_SS_ERR_SAV_TOO_SMALL:   return "archive too small";
	case GAMEOS_SS_ERR_SAV_INCOMPLETE:  return "archive incomplete";
	case GAMEOS_SS_ERR_SAV_TID_MISMATCH:return "title ID mismatch";
	case GAMEOS_SS_ERR_SAV_MISSING_PFS: return "archive missing sce_pfs";
	case GAMEOS_SS_ERR_SAV_SIZE_MISMATCH:return "archive size mismatch";
	case GAMEOS_SS_ERR_SAV_BAD_ENTRY:   return "invalid archive entry";
	case GAMEOS_SS_ERR_SAV_TRUNCATED:   return "archive truncated";
	case GAMEOS_SS_ERR_SAV_IO:          return "storage I/O error";
	default:                            return NULL;
	}
}

int gameos_restore_savestate_savedata(const GameosSaveStateItem *item, char *err_buf, size_t err_sz)
{
	if (!item)
		return -1;

	SceIoStat st;
	if (sceIoGetstat(item->gsv_path, &st) < 0 || st.st_size < (SceOff)GAMEOS_SS_PREFIX_BYTES) {
		if (err_buf && err_sz > 0)
			sce_paf_snprintf(err_buf, err_sz, "Save state file is missing or incomplete.");
		return -1;
	}

	/*
	 * Restore savedata strictly through gameos_loader.skprx (kernel mode,
	 * CRC32-verified, atomic directory swap with rollback, preserving Sony
	 * FAT 0x06/0x07 permissions). Legacy slot<N>_save folders are ignored so
	 * incomplete backups can never touch live ux0:user/00/savedata/.
	 */
	if (file_exists_nonempty(item->sav_path, NULL)) {
		if (!is_stub_fn_linked((const void *)gameosLoaderRestoreSavedata)) {
			if (err_buf && err_sz > 0)
				sce_paf_snprintf(
					err_buf, err_sz,
					"Install/Update GameOS and reboot before loading save states.");
			return -1;
		}

		const char *save_tid = item->meta.savedata_id[0]
			? item->meta.savedata_id
			: item->meta.title_id;

		GameosRestoreSaveRequest req;
		sce_paf_memset(&req, 0, sizeof(req));
		req.size = sizeof(req);
		sce_paf_snprintf(req.sav_path,    sizeof(req.sav_path),    "%s", item->sav_path);
		sce_paf_snprintf(req.savedata_id, sizeof(req.savedata_id), "%s", save_tid);

		int ret = gameosLoaderRestoreSavedata(&req);
		if (ret < 0) {
			if (err_buf && err_sz > 0) {
				const char *reason = restore_err_reason(ret);
				if (reason)
					sce_paf_snprintf(
						err_buf, err_sz,
						"Failed to restore savedata: %s (0x%08X). Live savedata was kept intact.",
						reason, (unsigned)ret);
				else
					sce_paf_snprintf(
						err_buf, err_sz,
						"Failed to restore savedata (0x%08X). Live savedata was kept intact.",
						(unsigned)ret);
			}
			return ret;
		}
	}

	sceIoSync("ux0:", 0);
	return 0;
}

int gameos_execute_load_state(const GameosSaveStateItem *item)
{
	if (!item)
		return -1;

	GameosLoadStateRequest req;
	sce_paf_memset(&req, 0, sizeof(req));
	req.size       = sizeof(req);
	req.fw_version = item->meta.fw_version;
	sce_paf_snprintf(req.rel_path, sizeof(req.rel_path), "%s", item->rel_path);

	return gameosLoaderLoadState(&req);
}

int gameos_delete_savestate(const GameosSaveStateItem *item)
{
	if (!item)
		return -1;

	char tmp_sav[GAMEOS_SS_PATH_MAX + 8u];
	sce_paf_snprintf(tmp_sav, sizeof(tmp_sav), "%s.tmp", item->sav_path);

	sceIoRemove(item->gsv_path);
	sceIoRemove(item->meta_path);
	sceIoRemove(item->sav_path);
	sceIoRemove(tmp_sav);
	remove_dir_tree(item->save_dir);
	sceIoSync("ux0:", 0);
	return 0;
}
