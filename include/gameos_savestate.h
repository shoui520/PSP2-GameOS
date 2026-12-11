/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Shared Compat SRAM layout and binary format definitions for save states
 *
 * Copyright (C) 2026 shoui520
 */

#pragma once

#include <stdint.h>

/* ============================================================================
 * Compat SRAM physical layout (0x1C000000..0x1C1FFFFF, 2 MiB)
 *
 * First MiB  (0x1C000000..0x1C0FFFFF): WBWA cached during bare-metal execution
 * Second MiB (0x1C100000..0x1C1FFFFF): Normal Non-Cacheable (L1 table, ADMA2
 *                                      descriptors, 4-core sync, DMA bounce,
 *                                      and LBA extent map)
 * ============================================================================ */

#define GAMEOS_SS_PAYLOAD_PA			0x1C000000u
#define GAMEOS_SS_PAYLOAD_MAX			0x00080000u	/* 512 KiB code + data + bss */
#define GAMEOS_SS_ARGS_PA				0x1C080000u	/* 16 KiB args handoff */
#define GAMEOS_SS_STACK_TOP_PA			0x1C100000u	/* Core 0 stack top */

#define GAMEOS_SS_L1_TABLE_PA			0x1C100000u	/* 16 KiB ARMv7 L1 table */
#define GAMEOS_SS_ADMA_DESC_PA			0x1C104000u	/* 16 KiB SDIF1 ADMA2 ring */
#define GAMEOS_SS_SYNC_PA				0x1C108000u	/* 32 KiB 4-core NC sync */
#define GAMEOS_SS_DMA_BUF_PA			0x1C110000u	/* 512 KiB SDIF1 DMA bounce */
#define GAMEOS_SS_DMA_BUF_SIZE			0x00080000u
#define GAMEOS_SS_EXTENTS_PA			0x1C190000u	/* 448 KiB LBA extent table */
#define GAMEOS_SS_EXTENTS_SIZE			0x00070000u

/* SKBL Compat SRAM resume & Venezia SPRAM hardware addresses */
#define GAMEOS_SS_RESUME_PA				0x1F000000u
#define GAMEOS_SS_CONTEXT_PA			0x1F001000u
#define GAMEOS_SS_CONTEXT_SIZE			0x00000068u
#define GAMEOS_SS_SPRAM_PA				0x1F840000u
#define GAMEOS_SS_SPRAM_SIZE			0x00020000u	/* 128 KiB Venezia SPRAM */

/* LPDDR2 & CDRAM physical windows covered by the 20 KiB page bitmaps */
#define GAMEOS_SS_DRAM_BASE				0x40200000u
#define GAMEOS_SS_DRAM_END				0x60000000u
#define GAMEOS_SS_DRAM_PAGES			((GAMEOS_SS_DRAM_END - GAMEOS_SS_DRAM_BASE) >> 12)
#define GAMEOS_SS_DRAM_BITMAP_BYTES		0x4000u		/* 16 KiB (covers 130,560 pages) */

#define GAMEOS_SS_CDRAM_BASE			0x20000000u
#define GAMEOS_SS_CDRAM_END				0x28000000u
#define GAMEOS_SS_CDRAM_PAGES			((GAMEOS_SS_CDRAM_END - GAMEOS_SS_CDRAM_BASE) >> 12)
#define GAMEOS_SS_CDRAM_BITMAP_BYTES	0x1000u		/* 4 KiB (covers 32,768 pages) */

#define GAMEOS_SS_BITMAP_TOTAL_BYTES	(GAMEOS_SS_DRAM_BITMAP_BYTES + GAMEOS_SS_CDRAM_BITMAP_BYTES)
#define GAMEOS_SS_PAGE_SIZE				0x1000u
#define GAMEOS_SS_SECTOR_SIZE			0x0200u

/* LZ4 streaming block geometry (16 pages = 64 KiB raw per chunk) */
#define GAMEOS_SS_CHUNK_PAGES			16u
#define GAMEOS_SS_CHUNK_RAW_MAX			(GAMEOS_SS_CHUNK_PAGES * GAMEOS_SS_PAGE_SIZE)

/* Fixed sector layout of a GSV1 save-state file */
#define GAMEOS_SS_SECT_HEADER			0u
#define GAMEOS_SS_SECT_CONTEXT			1u
#define GAMEOS_SS_SECT_SPRAM			2u
#define GAMEOS_SS_SECT_SPRAM_COUNT		(GAMEOS_SS_SPRAM_SIZE / GAMEOS_SS_SECTOR_SIZE)
#define GAMEOS_SS_SECT_MAPPED_BM		(GAMEOS_SS_SECT_SPRAM + GAMEOS_SS_SECT_SPRAM_COUNT)
#define GAMEOS_SS_SECT_BM_COUNT			(GAMEOS_SS_BITMAP_TOTAL_BYTES / GAMEOS_SS_SECTOR_SIZE)
#define GAMEOS_SS_SECT_NONZERO_BM		(GAMEOS_SS_SECT_MAPPED_BM + GAMEOS_SS_SECT_BM_COUNT)
#define GAMEOS_SS_SECT_DATA				(GAMEOS_SS_SECT_NONZERO_BM + GAMEOS_SS_SECT_BM_COUNT)
#define GAMEOS_SS_PREFIX_BYTES			(GAMEOS_SS_SECT_DATA * GAMEOS_SS_SECTOR_SIZE)

/* State, metadata & savedata archive magics, limits, and paths */
#define GAMEOS_SS_STATE_MAGIC			0x31565347u	/* "GSV1" */
#define GAMEOS_SS_META_MAGIC			0x314D5347u	/* "GSM1" */
#define GAMEOS_SS_SAV_MAGIC				0x31535647u	/* "GVS1" */
#define GAMEOS_SS_FORMAT_VERSION		1u
#define GAMEOS_SS_SAV_VERSION			1u

#define GAMEOS_SS_SAV_FLAG_COMPLETE		(1u << 0)
#define GAMEOS_SS_SAV_FLAG_HAS_PFS		(1u << 1)
#define GAMEOS_SS_SAV_FLAG_HAS_SYS		(1u << 2)
#define GAMEOS_SS_SAV_FLAG_NO_PFS		(1u << 3)

#define GAMEOS_SS_MAX_SLOTS				4u
#define GAMEOS_SS_MAX_PROCS				32u
#define GAMEOS_SS_RTC_CTX_SIZE			0x1C0u
#define GAMEOS_SS_PATH_MAX				128u
#define GAMEOS_SS_SAV_REL_MAX			256u
#define GAMEOS_SS_TITLEID_MAX			16u
#define GAMEOS_SS_TITLE_NAME_MAX		128u

#define GAMEOS_SS_ROOT_DIR				"ux0:gameos/savestates"
#define GAMEOS_SS_SAVEDATA_DIR			"ux0:user/00/savedata"

typedef enum GameosSaveStateMode {
	GAMEOS_SS_MODE_NONE = 0,
	GAMEOS_SS_MODE_SAVE = 1,
	GAMEOS_SS_MODE_LOAD = 2,
} GameosSaveStateMode;

typedef enum GameosSaveStateErr {
	GAMEOS_SS_OK                  =  0,
	GAMEOS_SS_ERR_INVALID_MODE    = -0x40,
	GAMEOS_SS_ERR_SDIF_INIT       = -0x41,
	GAMEOS_SS_ERR_SDIF_NO_CARD    = -0x42,
	GAMEOS_SS_ERR_SDIF_IO         = -0x43,
	GAMEOS_SS_ERR_FS_MOUNT        = -0x44,
	GAMEOS_SS_ERR_FS_OPEN         = -0x45,
	GAMEOS_SS_ERR_FS_EXTENTS      = -0x46,
	GAMEOS_SS_ERR_EXTENT_OVERFLOW = -0x47,
	GAMEOS_SS_ERR_BAD_MAGIC       = -0x48,
	GAMEOS_SS_ERR_BAD_VERSION     = -0x49,
	GAMEOS_SS_ERR_FW_MISMATCH     = -0x4A,
	GAMEOS_SS_ERR_BAD_CRC         = -0x4B,
	GAMEOS_SS_ERR_LZ4_CORRUPT     = -0x4C,
	GAMEOS_SS_ERR_NO_SD2VITA      = -0x4D,
	GAMEOS_SS_ERR_NO_SPACE        = -0x4E,
	GAMEOS_SS_ERR_NO_GAME         = -0x4F,
	GAMEOS_SS_ERR_BUSY            = -0x50,
	GAMEOS_SS_ERR_PREALLOC          = -0x51,
	GAMEOS_SS_ERR_SAVEDATA          = -0x52,
	GAMEOS_SS_ERR_SAV_TOO_SMALL     = -0x53,
	GAMEOS_SS_ERR_SAV_INCOMPLETE    = -0x54,
	GAMEOS_SS_ERR_SAV_TID_MISMATCH  = -0x55,
	GAMEOS_SS_ERR_SAV_MISSING_PFS   = -0x56,
	GAMEOS_SS_ERR_SAV_SIZE_MISMATCH = -0x57,
	GAMEOS_SS_ERR_SAV_BAD_ENTRY     = -0x58,
	GAMEOS_SS_ERR_SAV_TRUNCATED     = -0x59,
	GAMEOS_SS_ERR_SAV_IO            = -0x5A,
} GameosSaveStateErr;

/* Non-cacheable 4-core barrier at GAMEOS_SS_SYNC_PA */
typedef struct GameosSaveStateSync {
	volatile uint32_t enter_flag[4];
	volatile uint32_t exit_go;
	volatile uint32_t exit_ready[4];
	volatile uint32_t exit_release;
} GameosSaveStateSync;

/* Handoff struct at GAMEOS_SS_ARGS_PA (shared between kernel, loader, and bare metal) */
typedef struct GameosSaveStateArgs {
	uint32_t mode;								/* GameosSaveStateMode */
	uint32_t fw_version;						/* real CEX FW (GAMEOS_FW_360 / GAMEOS_FW_365) */
	uint32_t profile;							/* GameosProfile */
	uint32_t slot;								/* 1..4 */
	uint32_t is_dolce;							/* 1 on PSTV/Dolce, 0 on Vita 1000/2000 */
	uint32_t hardware_info;						/* SceKblParam.hardware_info (for SDIF1 mode) */
	uint32_t ttbcr_n;							/* kernel TTBCR.N (TTBR0 size = 4096 >> N) */
	uint32_t ttbr_count;						/* number of L1 page tables in ttbs[] */
	uint32_t ttbs[GAMEOS_SS_MAX_PROCS + 1u];	/* physical L1 page table addresses */
	char     rel_path[GAMEOS_SS_PATH_MAX];		/* FatFs path relative to ux0: root */
	char     title_id[GAMEOS_SS_TITLEID_MAX];
	uint8_t  rtc_ctx[GAMEOS_SS_RTC_CTX_SIZE];	/* live SceRtc context for post-LOAD sync */

	/* outputs filled by bare-metal savestate.bin */
	int32_t  result;							/* GameosSaveStateErr */
	uint32_t actual_bytes;						/* exact bytes written to slotN.gsv */
	uint32_t mapped_pages;						/* total mapped 4 KiB pages */
	uint32_t nonzero_pages;						/* non-zero mapped 4 KiB pages */
	uint32_t chunk_count;						/* LZ4 chunks written/read */
	uint32_t elapsed_ms;						/* bare-metal I/O duration in ms */
	uint32_t diag_step;							/* last stage reached in savestate_main */
	int32_t  diag_sub;							/* underlying sdif1/FatFs error code */
	uint32_t diag_reg0;							/* SDIF stage/ADMA/estat diagnostic word */
	uint32_t diag_reg1;							/* SDIF PIO-flag + present_state */
} GameosSaveStateArgs;

/* Sector 0 of slotN.gsv (padded to 512 bytes) */
typedef struct GameosStateHeader {
	uint32_t magic;								/* GAMEOS_SS_STATE_MAGIC */
	uint32_t version;							/* GAMEOS_SS_FORMAT_VERSION */
	uint32_t fw_version;						/* real CEX FW required to load */
	uint32_t profile;							/* GameosProfile active when saved */
	uint32_t total_file_bytes;					/* exact valid byte length of file */
	uint32_t mapped_pages;						/* count of set bits in mapped_bitmap */
	uint32_t nonzero_pages;						/* count of set bits in nonzero_bitmap */
	uint32_t chunk_count;						/* count of GameosLz4ChunkHeader blocks */
	uint32_t context_size;						/* GAMEOS_SS_CONTEXT_SIZE */
	uint32_t spram_size;						/* GAMEOS_SS_SPRAM_SIZE */
	uint32_t bitmap_bytes;						/* GAMEOS_SS_BITMAP_TOTAL_BYTES */
	uint32_t data_crc32;						/* CRC32 over LZ4 chunk stream */
	uint32_t header_crc32;						/* CRC32 of header with this field = 0 */
	char     title_id[GAMEOS_SS_TITLEID_MAX];
	uint8_t  reserved[GAMEOS_SS_SECTOR_SIZE - 52u - GAMEOS_SS_TITLEID_MAX];
} GameosStateHeader;

/* Header preceding each LZ4 block in the sector stream */
typedef struct GameosLz4ChunkHeader {
	uint32_t raw_size;							/* 4096..65536 */
	uint32_t comp_size;							/* <= raw_size; equal means raw uncompressed */
} GameosLz4ChunkHeader;

/* Fast UI metadata file: ux0:gameos/savestates/<TITLEID>/slot<N>.meta */
typedef struct GameosStateMeta {
	uint32_t magic;								/* GAMEOS_SS_META_MAGIC */
	uint32_t version;							/* GAMEOS_SS_FORMAT_VERSION */
	uint32_t valid;								/* 1 only after post-SAVE truncation & sync */
	uint32_t slot;								/* 1..4 */
	uint32_t fw_version;						/* GAMEOS_FW_360 or GAMEOS_FW_365 */
	uint32_t profile;							/* GameosProfile */
	uint32_t state_bytes;						/* final compressed slotN.gsv size */
	uint32_t mapped_bytes;						/* total mapped RAM bytes */
	uint32_t nonzero_bytes;						/* non-zero RAM bytes before LZ4 */
	uint16_t year;
	uint8_t  month;
	uint8_t  day;
	uint8_t  hour;
	uint8_t  minute;
	uint8_t  second;
	uint8_t  pad;
	char     title_id[GAMEOS_SS_TITLEID_MAX];
	char     savedata_id[GAMEOS_SS_TITLEID_MAX];
	char     title_name[GAMEOS_SS_TITLE_NAME_MAX];
} GameosStateMeta;

/* Savedata binary archive: ux0:gameos/savestates/<TITLEID>/slot<N>.sav */
typedef struct GameosSaveArchiveHeader {
	uint32_t magic;								/* GAMEOS_SS_SAV_MAGIC ("GVS1") */
	uint32_t version;							/* GAMEOS_SS_SAV_VERSION (1) */
	uint32_t flags;								/* GAMEOS_SS_SAV_FLAG_* */
	uint32_t entry_count;						/* total directory + file records */
	uint64_t payload_bytes;						/* bytes following this header */
	uint32_t payload_crc32;						/* IEEE CRC32 over all payload bytes */
	uint32_t root_mode;							/* root savedata dir SceIoStat.st_mode */
	uint32_t root_attr;							/* root savedata dir SceIoStat.st_attr */
	uint32_t reserved[3];
	char     savedata_id[GAMEOS_SS_TITLEID_MAX];
} GameosSaveArchiveHeader;

typedef struct GameosSaveArchiveDate {
	uint16_t year;
	uint16_t month;
	uint16_t day;
	uint16_t hour;
	uint16_t minute;
	uint16_t second;
	uint32_t microsecond;
} GameosSaveArchiveDate;

typedef struct GameosSaveArchiveEntry {
	uint32_t              is_dir;				/* 1 = directory, 0 = regular file */
	uint32_t              st_mode;				/* original SceIoStat.st_mode */
	uint32_t              st_attr;				/* original SceIoStat.st_attr */
	uint32_t              path_len;				/* relative path length (1..255, no NUL) */
	uint64_t              data_size;			/* file bytes following path (0 for dirs) */
	GameosSaveArchiveDate ctime;
	GameosSaveArchiveDate atime;
	GameosSaveArchiveDate mtime;
} GameosSaveArchiveEntry;

/* Loader syscall request to atomically restore savedata in kernel mode */
typedef struct GameosRestoreSaveRequest {
	uint32_t size;								/* sizeof(GameosRestoreSaveRequest) */
	char     sav_path[GAMEOS_SS_PATH_MAX];		/* e.g. "ux0:gameos/savestates/PCSB00001/slot1.sav" */
	char     savedata_id[GAMEOS_SS_TITLEID_MAX];/* e.g. "PCSB00001" */
	uint32_t reserved[4];
} GameosRestoreSaveRequest;

/* Loader syscall request from GameOS.vpk -> gameos_loader.skprx */
typedef struct GameosLoadStateRequest {
	uint32_t size;								/* sizeof(GameosLoadStateRequest) */
	uint32_t fw_version;						/* meta.fw_version */
	char     rel_path[GAMEOS_SS_PATH_MAX];		/* e.g. "gameos/savestates/PCSB00001/slot1.gsv" */
	uint32_t reserved[4];
} GameosLoadStateRequest;

/* Header read by load_state_trampoline.S at stage_pa + GAMEOS_OFF_TRAMP_HDR */
typedef struct GameosLoadTrampHeader {
	uint32_t          payload_off;
	uint32_t          payload_size;
	uint32_t          args_off;
	uint32_t          args_size;
	volatile uint32_t go_flag;
	volatile uint32_t arrived[4];
} GameosLoadTrampHeader;

#ifndef __ASSEMBLER__
#ifdef __cplusplus
static_assert(sizeof(GameosStateHeader) == GAMEOS_SS_SECTOR_SIZE, "GameosStateHeader size");
static_assert(sizeof(GameosSaveArchiveHeader) == 64u, "GameosSaveArchiveHeader size");
static_assert(sizeof(GameosSaveArchiveEntry) == 72u, "GameosSaveArchiveEntry size");
#else
_Static_assert(sizeof(GameosStateHeader) == GAMEOS_SS_SECTOR_SIZE, "GameosStateHeader size");
_Static_assert(sizeof(GameosSaveArchiveHeader) == 64u, "GameosSaveArchiveHeader size");
_Static_assert(sizeof(GameosSaveArchiveEntry) == 72u, "GameosSaveArchiveEntry size");
#endif
#endif

/* Syscalls exported by gameos_loader.skprx (stock OS) */
int gameosLoaderLoadState(const GameosLoadStateRequest *req);
int gameosLoaderRestoreSavedata(const GameosRestoreSaveRequest *req);
