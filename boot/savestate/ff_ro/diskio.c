// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Read-Only FatFs disk I/O glue over bare-metal SDIF Port 1
 *
 * Copyright (C) 2026 shoui520
 */

#include "diskio.h"
#include "../sdif1.h"

DSTATUS disk_initialize(BYTE pdrv)
{
	if (pdrv != 0u)
		return STA_NOINIT;

	return (sdif1_get_sector_count() != 0u) ? 0u : STA_NOINIT;
}

DSTATUS disk_status(BYTE pdrv)
{
	if (pdrv != 0u)
		return STA_NOINIT;

	return (sdif1_get_sector_count() != 0u) ? 0u : STA_NOINIT;
}

DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count)
{
	if (pdrv != 0u || !buff || count == 0u)
		return RES_PARERR;

	return (sdif1_read_sectors((uint32_t)sector, (uint32_t)count, buff) == SDIF1_OK)
		? RES_OK
		: RES_ERROR;
}

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff)
{
	if (pdrv != 0u)
		return RES_PARERR;

	switch (cmd) {
	case CTRL_SYNC:
		return RES_OK;
	case GET_SECTOR_COUNT:
		*(LBA_t *)buff = (LBA_t)sdif1_get_sector_count();
		return RES_OK;
	case GET_SECTOR_SIZE:
		*(WORD *)buff = 512u;
		return RES_OK;
	case GET_BLOCK_SIZE:
		*(DWORD *)buff = 1u;
		return RES_OK;
	default:
		return RES_PARERR;
	}
}
