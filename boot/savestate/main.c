// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Bare-metal GameOS save-state capture and restore engine
 *
 * Copyright (C) 2026 shoui520
 */

#include <stddef.h>
#include <stdint.h>

#include "../../include/gameos_savestate.h"
#include "ff_ro/ff.h"
#include "hw_syscon.h"
#include "lz4_tiny.h"
#include "sdif1.h"

/* ARMv7 short-descriptor page table masks */
#define L1_ENTRIES					4096u
#define L2_ENTRIES					256u
#define L1_TYPE_MASK				0x00000003u
#define L1_TYPE_PAGE_TABLE			0x00000001u
#define L1_TYPE_SECTION				0x00000002u
#define L1_SUPERSECTION_BIT			0x00040000u
#define L1_PAGE_TABLE_MASK			0xFFFFFC00u
#define L1_SECTION_MASK				0xFFF00000u
#define L1_SUPERSECTION_MASK		0xFF000000u
#define L2_TYPE_MASK				0x00000003u
#define L2_TYPE_LARGE				0x00000001u
#define L2_TYPE_SMALL_BIT			0x00000002u
#define L2_LARGE_MASK				0xFFFF0000u
#define L2_SMALL_MASK				0xFFFFF000u

#define SIZE_4K						0x00001000u
#define SIZE_64K					0x00010000u
#define SIZE_1M						0x00100000u
#define SIZE_16M					0x01000000u

#define PAGE_WORDS					(GAMEOS_SS_PAGE_SIZE / sizeof(uint32_t))
#define DMA_BUF_SECTORS				(GAMEOS_SS_DMA_BUF_SIZE / GAMEOS_SS_SECTOR_SIZE)
#define MAX_EXTENTS					((GAMEOS_SS_EXTENTS_SIZE / 8u) - 2u)
#define COMP_BUF_SIZE				((GAMEOS_SS_CHUNK_RAW_MAX + (GAMEOS_SS_CHUNK_RAW_MAX / 255u) + 64u) & ~3u)
#define LED_BLINK_ERROR_COUNT		6u
#define LED_BLINK_ERROR_US			120000u

typedef struct FileExtent {
	uint32_t lba;
	uint32_t sectors;
} FileExtent;

typedef struct ExtentMap {
	FileExtent *extents;
	uint32_t    count;
	uint32_t    total_sectors;
	uint32_t    file_size;
} ExtentMap;

typedef struct SectorStream {
	ExtentMap *map;
	uint8_t   *buf;				/* GAMEOS_SS_DMA_BUF_PA (512 KiB NC) */
	uint32_t   file_sect;		/* next logical sector to read/write */
	uint32_t   pos;				/* current byte offset within buf */
	uint32_t   valid;			/* valid bytes loaded in buf (read mode) */
	uint32_t   bytes_total;		/* total bytes streamed */
	int        led_phase;
} SectorStream;

/* Placed in WBWA cached .bss inside 0x1C000000..0x1C07FFFF */
static uint8_t  g_mapped_bm[GAMEOS_SS_BITMAP_TOTAL_BYTES];
static uint8_t  g_nonzero_bm[GAMEOS_SS_BITMAP_TOTAL_BYTES];
static uint16_t g_lz4_hash[LZ4_HASH_ENTRIES];
static uint8_t  g_raw_chunk[GAMEOS_SS_CHUNK_RAW_MAX];
static uint8_t  g_comp_chunk[COMP_BUF_SIZE];
static FATFS    g_fatfs;
static FIL      g_fil;

/* Freestanding memory helpers required by GCC and FatFs */
void *memcpy(void *dst, const void *src, size_t n)
{
	uint8_t *d       = (uint8_t *)dst;
	const uint8_t *s = (const uint8_t *)src;

	if ((((uintptr_t)d | (uintptr_t)s) & 3u) == 0u) {
		uint32_t *d32       = (uint32_t *)d;
		const uint32_t *s32 = (const uint32_t *)s;
		while (n >= 16u) {
			d32[0] = s32[0];
			d32[1] = s32[1];
			d32[2] = s32[2];
			d32[3] = s32[3];
			d32 += 4;
			s32 += 4;
			n   -= 16u;
		}
		while (n >= 4u) {
			*d32++ = *s32++;
			n -= 4u;
		}
		d = (uint8_t *)d32;
		s = (const uint8_t *)s32;
	}

	while (n--)
		*d++ = *s++;

	return dst;
}

void *memset(void *dst, int c, size_t n)
{
	uint8_t *d = (uint8_t *)dst;
	uint8_t v  = (uint8_t)c;

	if (((uintptr_t)d & 3u) == 0u && n >= 4u) {
		uint32_t w  = (uint32_t)v * 0x01010101u;
		uint32_t *p = (uint32_t *)d;
		while (n >= 16u) {
			p[0] = w;
			p[1] = w;
			p[2] = w;
			p[3] = w;
			p += 4;
			n -= 16u;
		}
		while (n >= 4u) {
			*p++ = w;
			n -= 4u;
		}
		d = (uint8_t *)p;
	}

	while (n--)
		*d++ = v;

	return dst;
}

int memcmp(const void *a, const void *b, size_t n)
{
	const uint8_t *pa = (const uint8_t *)a;
	const uint8_t *pb = (const uint8_t *)b;

	while (n--) {
		if (*pa != *pb)
			return (int)*pa - (int)*pb;
		pa++;
		pb++;
	}

	return 0;
}

void *memmove(void *dst, const void *src, size_t n)
{
	uint8_t *d       = (uint8_t *)dst;
	const uint8_t *s = (const uint8_t *)src;

	if (d < s || d >= s + n)
		return memcpy(dst, src, n);

	d += n;
	s += n;
	while (n--)
		*--d = *--s;

	return dst;
}

/* ============================================================================
 * Physical page bitmaps (16 KiB LPDDR2 + 4 KiB CDRAM)
 * ============================================================================ */

static inline void bm_set(uint8_t *bm, uint32_t bit)
{
	bm[bit >> 3] |= (uint8_t)(1u << (bit & 7u));
}

static inline int bm_test(const uint8_t *bm, uint32_t bit)
{
	return (bm[bit >> 3] >> (bit & 7u)) & 1;
}

static void mark_dram_range(uint32_t start, uint32_t end)
{
	if (end <= GAMEOS_SS_DRAM_BASE || start >= GAMEOS_SS_DRAM_END)
		return;
	if (start < GAMEOS_SS_DRAM_BASE)
		start = GAMEOS_SS_DRAM_BASE;
	if (end > GAMEOS_SS_DRAM_END)
		end = GAMEOS_SS_DRAM_END;

	uint32_t first = (start - GAMEOS_SS_DRAM_BASE) >> 12;
	uint32_t last  = (end   - GAMEOS_SS_DRAM_BASE) >> 12;

	for (uint32_t p = first; p < last; p++)
		bm_set(g_mapped_bm, p);
}

static void mark_cdram_range(uint32_t start, uint32_t end)
{
	if (end <= GAMEOS_SS_CDRAM_BASE || start >= GAMEOS_SS_CDRAM_END)
		return;
	if (start < GAMEOS_SS_CDRAM_BASE)
		start = GAMEOS_SS_CDRAM_BASE;
	if (end > GAMEOS_SS_CDRAM_END)
		end = GAMEOS_SS_CDRAM_END;

	uint32_t base_bit = GAMEOS_SS_DRAM_BITMAP_BYTES * 8u;
	uint32_t first    = (start - GAMEOS_SS_CDRAM_BASE) >> 12;
	uint32_t last     = (end   - GAMEOS_SS_CDRAM_BASE) >> 12;

	for (uint32_t p = first; p < last; p++)
		bm_set(g_mapped_bm, base_bit + p);
}

static void mark_pa_range(uint32_t pa, uint32_t size)
{
	if (size == 0u || pa > 0xFFFFFFFFu - size)
		return;

	uint32_t end = pa + size;
	mark_dram_range(pa, end);
	mark_cdram_range(pa, end);
}

static int pa_is_valid_ram(uint32_t pa)
{
	return (pa >= GAMEOS_SS_DRAM_BASE && pa < GAMEOS_SS_DRAM_END) ||
	       (pa >= GAMEOS_SS_CDRAM_BASE && pa < GAMEOS_SS_CDRAM_END);
}

static void walk_l2_table(uint32_t l2_pa)
{
	if (!pa_is_valid_ram(l2_pa))
		return;

	mark_pa_range(l2_pa & ~(SIZE_4K - 1u), SIZE_4K);
	const uint32_t *tbl = (const uint32_t *)(uintptr_t)l2_pa;

	for (uint32_t i = 0; i < L2_ENTRIES; i++) {
		uint32_t entry = tbl[i];
		uint32_t type  = entry & L2_TYPE_MASK;

		if (type == 0u)
			continue;

		if (type == L2_TYPE_LARGE) {
			mark_pa_range(entry & L2_LARGE_MASK, SIZE_64K);
			i += 15u;
		} else if (entry & L2_TYPE_SMALL_BIT) {
			mark_pa_range(entry & L2_SMALL_MASK, SIZE_4K);
		}
	}
}

static void walk_l1_table(uint32_t l1_pa, uint32_t entries)
{
	if (!pa_is_valid_ram(l1_pa) || entries == 0u)
		return;

	if (entries > L1_ENTRIES)
		entries = L1_ENTRIES;

	uint32_t table_bytes = ((entries * (uint32_t)sizeof(uint32_t)) + (SIZE_4K - 1u)) & ~(SIZE_4K - 1u);
	mark_pa_range(l1_pa & ~(SIZE_4K - 1u), table_bytes);
	const uint32_t *tbl = (const uint32_t *)(uintptr_t)l1_pa;

	for (uint32_t i = 0; i < entries; i++) {
		uint32_t entry = tbl[i];
		uint32_t type  = entry & L1_TYPE_MASK;

		if (type == L1_TYPE_PAGE_TABLE) {
			walk_l2_table(entry & L1_PAGE_TABLE_MASK);
		} else if (type == L1_TYPE_SECTION) {
			if (entry & L1_SUPERSECTION_BIT) {
				mark_pa_range(entry & L1_SUPERSECTION_MASK, SIZE_16M);
				i += 15u;
			} else {
				mark_pa_range(entry & L1_SECTION_MASK, SIZE_1M);
			}
		}
	}
}

static int page_is_all_zero(const void *page_ptr)
{
	const uint32_t *p = (const uint32_t *)page_ptr;
	for (uint32_t i = 0; i < PAGE_WORDS; i += 4u) {
		if ((p[i] | p[i + 1u] | p[i + 2u] | p[i + 3u]) != 0u)
			return 0;
	}
	return 1;
}

static uint32_t bit_to_pa(uint32_t bit)
{
	uint32_t cdram_bit_base = GAMEOS_SS_DRAM_BITMAP_BYTES * 8u;
	if (bit < cdram_bit_base)
		return GAMEOS_SS_DRAM_BASE + (bit << 12);
	return GAMEOS_SS_CDRAM_BASE + ((bit - cdram_bit_base) << 12);
}

static int bit_in_valid_page_range(uint32_t bit)
{
	uint32_t cdram_bit_base = GAMEOS_SS_DRAM_BITMAP_BYTES * 8u;
	if (bit < GAMEOS_SS_DRAM_PAGES)
		return 1;
	if (bit >= cdram_bit_base && (bit - cdram_bit_base) < GAMEOS_SS_CDRAM_PAGES)
		return 1;
	return 0;
}

/* ============================================================================
 * Read-Only FatFs -> LBA Extent Map & Multi-Sector ADMA2 I/O
 * ============================================================================ */

static int resolve_extents(
	const char *rel_path,
	ExtentMap *out_map,
	GameosSaveStateArgs *pargs)
{
	memset(out_map, 0, sizeof(*out_map));

	pargs->diag_step = 3u;
	FRESULT fres = f_mount(&g_fatfs, "0:", 1);
	if (fres != FR_OK) {
		pargs->diag_sub = (int32_t)fres;
		return GAMEOS_SS_ERR_FS_MOUNT;
	}

	pargs->diag_step = 4u;
	fres = f_open(&g_fil, rel_path, FA_READ);
	if (fres != FR_OK) {
		pargs->diag_sub = (int32_t)fres;
		f_mount(NULL, "0:", 0);
		return GAMEOS_SS_ERR_FS_OPEN;
	}

	pargs->diag_step = 5u;
	DWORD *cltbl = (DWORD *)GAMEOS_SS_EXTENTS_PA;
	cltbl[0]     = (DWORD)(GAMEOS_SS_EXTENTS_SIZE / sizeof(DWORD));
	g_fil.cltbl  = cltbl;

	fres = f_lseek(&g_fil, CREATE_LINKMAP);
	uint32_t fsize = (uint32_t)f_size(&g_fil);

	if (fres != FR_OK || fsize < GAMEOS_SS_PREFIX_BYTES) {
		pargs->diag_sub = (fres != FR_OK) ? (int32_t)fres : -1;
		f_close(&g_fil);
		f_mount(NULL, "0:", 0);
		return GAMEOS_SS_ERR_FS_EXTENTS;
	}

	/* Convert FatFs (ncl, start_clst) CLMT pairs in place into (lba, sectors) extents */
	DWORD *src_pair = cltbl + 1;
	FileExtent *dst = (FileExtent *)GAMEOS_SS_EXTENTS_PA;
	uint32_t count  = 0;
	uint32_t total  = 0;

	while (src_pair[0] != 0u) {
		if (count >= MAX_EXTENTS) {
			f_close(&g_fil);
			f_mount(NULL, "0:", 0);
			return GAMEOS_SS_ERR_FS_EXTENTS;
		}

		uint32_t ncl     = (uint32_t)src_pair[0];
		uint32_t tcl     = (uint32_t)src_pair[1];
		uint32_t lba     = (uint32_t)g_fatfs.database + (tcl - 2u) * (uint32_t)g_fatfs.csize;
		uint32_t sectors = ncl * (uint32_t)g_fatfs.csize;

		dst[count].lba     = lba;
		dst[count].sectors = sectors;
		total += sectors;
		count++;
		src_pair += 2;
	}

	f_close(&g_fil);
	f_mount(NULL, "0:", 0);

	if (count == 0u || total < GAMEOS_SS_SECT_DATA)
		return GAMEOS_SS_ERR_FS_EXTENTS;

	out_map->extents       = dst;
	out_map->count         = count;
	out_map->total_sectors = total;
	out_map->file_size     = fsize;
	return GAMEOS_SS_OK;
}

static int extent_rw_sectors(
	const ExtentMap *map,
	uint32_t logical_sect,
	uint32_t count,
	void *buf,
	int is_write)
{
	if (logical_sect + count > map->total_sectors)
		return GAMEOS_SS_ERR_EXTENT_OVERFLOW;

	/* Locate starting extent */
	uint32_t ext_idx = 0;
	uint32_t skip    = logical_sect;

	while (ext_idx < map->count && skip >= map->extents[ext_idx].sectors) {
		skip -= map->extents[ext_idx].sectors;
		ext_idx++;
	}

	uint8_t *ptr = (uint8_t *)buf;

	while (count > 0u) {
		if (ext_idx >= map->count)
			return GAMEOS_SS_ERR_EXTENT_OVERFLOW;

		uint32_t avail = map->extents[ext_idx].sectors - skip;
		uint32_t n     = (count < avail) ? count : avail;
		uint32_t lba   = map->extents[ext_idx].lba + skip;

		int ret = is_write
			? sdif1_write_sectors(lba, n, ptr)
			: sdif1_read_sectors(lba, n, ptr);
		if (ret < 0)
			return GAMEOS_SS_ERR_SDIF_IO;

		ptr   += n * GAMEOS_SS_SECTOR_SIZE;
		count -= n;
		skip   = 0u;
		ext_idx++;
	}

	return GAMEOS_SS_OK;
}

/* ============================================================================
 * 512 KiB Non-Cacheable Buffered Sector Stream
 * ============================================================================ */

static void stream_init(SectorStream *st, ExtentMap *map, uint32_t start_sect)
{
	st->map         = map;
	st->buf         = (uint8_t *)GAMEOS_SS_DMA_BUF_PA;
	st->file_sect   = start_sect;
	st->pos         = 0u;
	st->valid       = 0u;
	st->bytes_total = 0u;
	st->led_phase   = 1;
}

static int stream_flush_write(SectorStream *st, int pad_final)
{
	if (st->pos == 0u)
		return GAMEOS_SS_OK;

	uint32_t aligned = st->pos;
	if (pad_final) {
		uint32_t rem = aligned & (GAMEOS_SS_SECTOR_SIZE - 1u);
		if (rem != 0u) {
			uint32_t pad = GAMEOS_SS_SECTOR_SIZE - rem;
			memset(st->buf + aligned, 0, pad);
			aligned += pad;
		}
	}

	uint32_t sectors = aligned / GAMEOS_SS_SECTOR_SIZE;
	int ret = extent_rw_sectors(st->map, st->file_sect, sectors, st->buf, 1);
	if (ret < 0)
		return ret;

	st->file_sect += sectors;
	st->pos        = 0u;

	st->led_phase ^= 1;
	hw_syscon_gc_led(st->led_phase);
	return GAMEOS_SS_OK;
}

static int stream_write(SectorStream *st, const void *src, uint32_t len)
{
	const uint8_t *p = (const uint8_t *)src;

	while (len > 0u) {
		uint32_t space = GAMEOS_SS_DMA_BUF_SIZE - st->pos;
		uint32_t n     = (len < space) ? len : space;

		memcpy(st->buf + st->pos, p, n);
		st->pos         += n;
		st->bytes_total += n;
		p               += n;
		len             -= n;

		if (st->pos == GAMEOS_SS_DMA_BUF_SIZE) {
			int ret = stream_flush_write(st, 0);
			if (ret < 0)
				return ret;
		}
	}

	return GAMEOS_SS_OK;
}

static int stream_refill_read(SectorStream *st)
{
	uint32_t remaining_sects = st->map->total_sectors - st->file_sect;
	if (remaining_sects == 0u)
		return GAMEOS_SS_ERR_EXTENT_OVERFLOW;

	uint32_t n = (remaining_sects > DMA_BUF_SECTORS) ? DMA_BUF_SECTORS : remaining_sects;
	int ret = extent_rw_sectors(st->map, st->file_sect, n, st->buf, 0);
	if (ret < 0)
		return ret;

	st->file_sect += n;
	st->pos        = 0u;
	st->valid      = n * GAMEOS_SS_SECTOR_SIZE;

	st->led_phase ^= 1;
	hw_syscon_gc_led(st->led_phase);
	return GAMEOS_SS_OK;
}

static int stream_read(SectorStream *st, void *dst, uint32_t len)
{
	uint8_t *p = (uint8_t *)dst;

	while (len > 0u) {
		if (st->pos == st->valid) {
			int ret = stream_refill_read(st);
			if (ret < 0)
				return ret;
		}

		uint32_t avail = st->valid - st->pos;
		uint32_t n     = (len < avail) ? len : avail;

		memcpy(p, st->buf + st->pos, n);
		st->pos         += n;
		st->bytes_total += n;
		p               += n;
		len             -= n;
	}

	return GAMEOS_SS_OK;
}

/* ============================================================================
 * SAVE & LOAD Pipeline (Zero-Page Skip + 64 KiB LZ4 Framing)
 * ============================================================================ */

static int emit_lz4_chunk(
	SectorStream *st,
	uint32_t raw_len,
	uint32_t *crc_io,
	uint32_t *chunk_count_io)
{
	uint32_t comp_len = lz4_compress_block(
		g_raw_chunk,
		raw_len,
		g_comp_chunk,
		sizeof(g_comp_chunk),
		g_lz4_hash);

	const uint8_t *payload = g_comp_chunk;
	if (comp_len == 0u || comp_len >= raw_len) {
		comp_len = raw_len;
		payload  = g_raw_chunk;
	}

	GameosLz4ChunkHeader chdr = {
		.raw_size  = raw_len,
		.comp_size = comp_len,
	};

	*crc_io = crc32_update(*crc_io, &chdr, sizeof(chdr));
	*crc_io = crc32_update(*crc_io, payload, comp_len);

	int ret = stream_write(st, &chdr, sizeof(chdr));
	if (ret < 0)
		return ret;

	ret = stream_write(st, payload, comp_len);
	if (ret < 0)
		return ret;

	(*chunk_count_io)++;
	return GAMEOS_SS_OK;
}

static int do_save_state(GameosSaveStateArgs *pargs, ExtentMap *map)
{
	memset(g_mapped_bm,  0, sizeof(g_mapped_bm));
	memset(g_nonzero_bm, 0, sizeof(g_nonzero_bm));

	/* Walk every process TTBR1 (4096 entries) and kernel TTBR0 (4096 >> TTBCR.N entries) */
	uint32_t n_ttb = pargs->ttbr_count;
	if (n_ttb > GAMEOS_SS_MAX_PROCS + 1u)
		n_ttb = GAMEOS_SS_MAX_PROCS + 1u;

	uint32_t ttbr0_entries = L1_ENTRIES >> (pargs->ttbcr_n & 7u);
	for (uint32_t i = 0; i < n_ttb; i++) {
		uint32_t entries = (i + 1u == n_ttb) ? ttbr0_entries : L1_ENTRIES;
		walk_l1_table(pargs->ttbs[i], entries);
	}

	/* Stream non-zero mapped pages in 64 KiB LZ4 chunks starting at sector 338 */
	SectorStream st;
	stream_init(&st, map, GAMEOS_SS_SECT_DATA);

	uint32_t total_bits    = GAMEOS_SS_BITMAP_TOTAL_BYTES * 8u;
	uint32_t mapped_cnt    = 0u;
	uint32_t nonzero_cnt   = 0u;
	uint32_t chunk_cnt     = 0u;
	uint32_t chunk_fill    = 0u;
	uint32_t data_crc      = 0u;

	for (uint32_t bit = 0; bit < total_bits; bit++) {
		if (!bm_test(g_mapped_bm, bit) || !bit_in_valid_page_range(bit))
			continue;

		mapped_cnt++;
		const void *page = (const void *)(uintptr_t)bit_to_pa(bit);

		if (page_is_all_zero(page))
			continue;

		bm_set(g_nonzero_bm, bit);
		nonzero_cnt++;

		memcpy(g_raw_chunk + chunk_fill, page, GAMEOS_SS_PAGE_SIZE);
		chunk_fill += GAMEOS_SS_PAGE_SIZE;

		if (chunk_fill == GAMEOS_SS_CHUNK_RAW_MAX) {
			int ret = emit_lz4_chunk(&st, chunk_fill, &data_crc, &chunk_cnt);
			if (ret < 0)
				return ret;
			chunk_fill = 0u;
		}
	}

	if (chunk_fill > 0u) {
		int ret = emit_lz4_chunk(&st, chunk_fill, &data_crc, &chunk_cnt);
		if (ret < 0)
			return ret;
	}

	int ret = stream_flush_write(&st, 1);
	if (ret < 0)
		return ret;

	uint32_t total_bytes = GAMEOS_SS_PREFIX_BYTES + st.bytes_total;
	uint32_t aligned_end = (total_bytes + GAMEOS_SS_SECTOR_SIZE - 1u) & ~(GAMEOS_SS_SECTOR_SIZE - 1u);

	/* Build atomic prefix (sectors 0..337 = 169 KiB) inside NC DMA bounce buffer */
	uint8_t *prefix = (uint8_t *)GAMEOS_SS_DMA_BUF_PA;
	memset(prefix, 0, GAMEOS_SS_PREFIX_BYTES);

	GameosStateHeader *hdr = (GameosStateHeader *)(prefix + GAMEOS_SS_SECT_HEADER * GAMEOS_SS_SECTOR_SIZE);
	hdr->magic            = GAMEOS_SS_STATE_MAGIC;
	hdr->version          = GAMEOS_SS_FORMAT_VERSION;
	hdr->fw_version       = pargs->fw_version;
	hdr->profile          = pargs->profile;
	hdr->total_file_bytes = aligned_end;
	hdr->mapped_pages     = mapped_cnt;
	hdr->nonzero_pages    = nonzero_cnt;
	hdr->chunk_count      = chunk_cnt;
	hdr->context_size     = GAMEOS_SS_CONTEXT_SIZE;
	hdr->spram_size       = GAMEOS_SS_SPRAM_SIZE;
	hdr->bitmap_bytes     = GAMEOS_SS_BITMAP_TOTAL_BYTES;
	hdr->data_crc32       = data_crc;
	hdr->header_crc32     = 0u;
	memcpy(hdr->title_id, pargs->title_id, sizeof(hdr->title_id));
	hdr->header_crc32     = crc32_update(0u, hdr, sizeof(*hdr));

	/* Sector 1: SceSysconResumeContext (0x68 bytes from 0x1F001000) */
	memcpy(prefix + GAMEOS_SS_SECT_CONTEXT * GAMEOS_SS_SECTOR_SIZE,
	       (const void *)GAMEOS_SS_CONTEXT_PA,
	       GAMEOS_SS_CONTEXT_SIZE);

	/* Sectors 2..257: 128 KiB Venezia SPRAM (0x1F840000) */
	memcpy(prefix + GAMEOS_SS_SECT_SPRAM * GAMEOS_SS_SECTOR_SIZE,
	       (const void *)GAMEOS_SS_SPRAM_PA,
	       GAMEOS_SS_SPRAM_SIZE);

	/* Sectors 258..297 & 298..337: mapped & nonzero 20 KiB page bitmaps */
	memcpy(prefix + GAMEOS_SS_SECT_MAPPED_BM * GAMEOS_SS_SECTOR_SIZE,
	       g_mapped_bm,
	       GAMEOS_SS_BITMAP_TOTAL_BYTES);
	memcpy(prefix + GAMEOS_SS_SECT_NONZERO_BM * GAMEOS_SS_SECTOR_SIZE,
	       g_nonzero_bm,
	       GAMEOS_SS_BITMAP_TOTAL_BYTES);

	ret = extent_rw_sectors(map, GAMEOS_SS_SECT_HEADER, GAMEOS_SS_SECT_DATA, prefix, 1);
	if (ret < 0)
		return ret;

	pargs->actual_bytes  = aligned_end;
	pargs->mapped_pages  = mapped_cnt;
	pargs->nonzero_pages = nonzero_cnt;
	pargs->chunk_count   = chunk_cnt;
	return GAMEOS_SS_OK;
}

static int do_load_state(GameosSaveStateArgs *pargs, ExtentMap *map)
{
	/* Read and validate full 169 KiB prefix BEFORE touching DRAM/CDRAM/Context */
	uint8_t *prefix = (uint8_t *)GAMEOS_SS_DMA_BUF_PA;
	int ret = extent_rw_sectors(map, GAMEOS_SS_SECT_HEADER, GAMEOS_SS_SECT_DATA, prefix, 0);
	if (ret < 0)
		return ret;

	GameosStateHeader hdr;
	memcpy(&hdr, prefix + GAMEOS_SS_SECT_HEADER * GAMEOS_SS_SECTOR_SIZE, sizeof(hdr));

	if (hdr.magic != GAMEOS_SS_STATE_MAGIC)
		return GAMEOS_SS_ERR_BAD_MAGIC;
	if (hdr.version != GAMEOS_SS_FORMAT_VERSION)
		return GAMEOS_SS_ERR_BAD_VERSION;
	if (hdr.fw_version != pargs->fw_version)
		return GAMEOS_SS_ERR_FW_MISMATCH;
	if (hdr.context_size != GAMEOS_SS_CONTEXT_SIZE ||
	    hdr.spram_size   != GAMEOS_SS_SPRAM_SIZE ||
	    hdr.bitmap_bytes != GAMEOS_SS_BITMAP_TOTAL_BYTES)
		return GAMEOS_SS_ERR_BAD_VERSION;

	uint32_t expected_hcrc = hdr.header_crc32;
	hdr.header_crc32 = 0u;
	if (crc32_update(0u, &hdr, sizeof(hdr)) != expected_hcrc)
		return GAMEOS_SS_ERR_BAD_CRC;

	/* Stage bitmaps into cached .bss and restore Context + Venezia SPRAM */
	memcpy(g_mapped_bm,
	       prefix + GAMEOS_SS_SECT_MAPPED_BM * GAMEOS_SS_SECTOR_SIZE,
	       GAMEOS_SS_BITMAP_TOTAL_BYTES);
	memcpy(g_nonzero_bm,
	       prefix + GAMEOS_SS_SECT_NONZERO_BM * GAMEOS_SS_SECTOR_SIZE,
	       GAMEOS_SS_BITMAP_TOTAL_BYTES);

	uint8_t saved_ctx[GAMEOS_SS_CONTEXT_SIZE];
	memcpy(saved_ctx,
	       prefix + GAMEOS_SS_SECT_CONTEXT * GAMEOS_SS_SECTOR_SIZE,
	       GAMEOS_SS_CONTEXT_SIZE);

	memcpy((void *)GAMEOS_SS_SPRAM_PA,
	       prefix + GAMEOS_SS_SECT_SPRAM * GAMEOS_SS_SECTOR_SIZE,
	       GAMEOS_SS_SPRAM_SIZE);

	/* Fast zero-fill all mapped pages that were skipped as all-zero on SAVE */
	uint32_t total_bits = GAMEOS_SS_BITMAP_TOTAL_BYTES * 8u;
	for (uint32_t bit = 0; bit < total_bits; bit++) {
		if (bm_test(g_mapped_bm, bit) && !bm_test(g_nonzero_bm, bit) && bit_in_valid_page_range(bit))
			memset((void *)(uintptr_t)bit_to_pa(bit), 0, GAMEOS_SS_PAGE_SIZE);
	}

	/* Stream LZ4 chunks starting at sector 338 and scatter directly to RAM */
	SectorStream st;
	stream_init(&st, map, GAMEOS_SS_SECT_DATA);

	uint32_t bit          = 0u;
	uint32_t restored     = 0u;
	uint32_t data_crc     = 0u;

	for (uint32_t c = 0; c < hdr.chunk_count; c++) {
		GameosLz4ChunkHeader chdr;
		ret = stream_read(&st, &chdr, sizeof(chdr));
		if (ret < 0)
			return ret;

		if (chdr.raw_size == 0u ||
		    chdr.raw_size > GAMEOS_SS_CHUNK_RAW_MAX ||
		    (chdr.raw_size & (GAMEOS_SS_PAGE_SIZE - 1u)) != 0u ||
		    chdr.comp_size == 0u ||
		    chdr.comp_size > chdr.raw_size)
			return GAMEOS_SS_ERR_LZ4_CORRUPT;

		data_crc = crc32_update(data_crc, &chdr, sizeof(chdr));

		if (chdr.comp_size == chdr.raw_size) {
			ret = stream_read(&st, g_raw_chunk, chdr.raw_size);
			if (ret < 0)
				return ret;
			data_crc = crc32_update(data_crc, g_raw_chunk, chdr.raw_size);
		} else {
			ret = stream_read(&st, g_comp_chunk, chdr.comp_size);
			if (ret < 0)
				return ret;
			data_crc = crc32_update(data_crc, g_comp_chunk, chdr.comp_size);

			if (lz4_decompress_block(g_comp_chunk, chdr.comp_size, g_raw_chunk, chdr.raw_size) < 0)
				return GAMEOS_SS_ERR_LZ4_CORRUPT;
		}

		uint32_t pages_in_chunk = chdr.raw_size >> 12;
		for (uint32_t p = 0; p < pages_in_chunk; p++) {
			while (bit < total_bits && (!bm_test(g_nonzero_bm, bit) || !bit_in_valid_page_range(bit)))
				bit++;

			if (bit >= total_bits)
				return GAMEOS_SS_ERR_LZ4_CORRUPT;

			memcpy((void *)(uintptr_t)bit_to_pa(bit),
			       g_raw_chunk + (p << 12),
			       GAMEOS_SS_PAGE_SIZE);
			bit++;
			restored++;
		}
	}

	if (restored != hdr.nonzero_pages || data_crc != hdr.data_crc32)
		return GAMEOS_SS_ERR_BAD_CRC;

	/* Commit GameOS's saved resume context last so 0x1F000000 resumes GameOS */
	memcpy((void *)GAMEOS_SS_CONTEXT_PA, saved_ctx, GAMEOS_SS_CONTEXT_SIZE);

	pargs->profile       = hdr.profile;
	pargs->actual_bytes  = hdr.total_file_bytes;
	pargs->mapped_pages  = hdr.mapped_pages;
	pargs->nonzero_pages = hdr.nonzero_pages;
	pargs->chunk_count   = hdr.chunk_count;
	return GAMEOS_SS_OK;
}

static void blink_error_and_reboot(void)
{
	for (uint32_t i = 0; i < LED_BLINK_ERROR_COUNT; i++) {
		hw_syscon_gc_led(1);
		hw_delay_us(LED_BLINK_ERROR_US);
		hw_syscon_gc_led(0);
		hw_delay_us(LED_BLINK_ERROR_US);
	}
	hw_syscon_cold_reset();
}

void savestate_main(void)
{
	GameosSaveStateArgs *pargs = (GameosSaveStateArgs *)GAMEOS_SS_ARGS_PA;
	uint32_t t0 = hw_time_us();

	pargs->diag_step = 1u;
	pargs->diag_sub  = 0;
	pargs->diag_reg0 = 0u;
	pargs->diag_reg1 = 0u;

	hw_syscon_init();
	hw_syscon_gc_led(1);

	int ret = GAMEOS_SS_ERR_INVALID_MODE;
	int sd_up = 0;

	if (pargs->mode != GAMEOS_SS_MODE_SAVE && pargs->mode != GAMEOS_SS_MODE_LOAD)
		goto finish;

	pargs->diag_step = 2u;
	int sd_ret = sdif1_init((int)pargs->is_dolce, pargs->hardware_info);
	if (sd_ret < 0) {
		pargs->diag_sub = sd_ret;
		ret = (sd_ret == SDIF1_ERR_NO_CARD) ? GAMEOS_SS_ERR_SDIF_NO_CARD : GAMEOS_SS_ERR_SDIF_INIT;
		goto finish;
	}
	sd_up = 1;

	ExtentMap map;
	ret = resolve_extents(pargs->rel_path, &map, pargs);
	if (ret < 0)
		goto finish;

	if (pargs->mode == GAMEOS_SS_MODE_SAVE) {
		pargs->diag_step = 6u;
		ret = do_save_state(pargs, &map);
	} else {
		pargs->diag_step = 7u;
		ret = do_load_state(pargs, &map);
	}

	if (ret == GAMEOS_SS_OK)
		pargs->diag_step = 8u;

finish:
	sdif1_get_diag(&pargs->diag_reg0, &pargs->diag_reg1);

	if (sd_up)
		sdif1_deinit();

	hw_syscon_gc_led(0);

	pargs->result     = ret;
	pargs->elapsed_ms = (uint32_t)(hw_time_us() - t0) / 1000u;

	/* On LOAD failure, 0x1F001000 still holds loader's trampoline: cold-reset safely back to stock OS */
	if (pargs->mode == GAMEOS_SS_MODE_LOAD && ret < 0)
		blink_error_and_reboot();
}
