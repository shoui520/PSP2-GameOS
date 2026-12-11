/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Read-Only FatFs disk I/O interface definitions
 *
 * Copyright (C) 2026 shoui520
 */

#ifndef GAMEOS_FF_DISKIO_H
#define GAMEOS_FF_DISKIO_H

#include "ff.h"

typedef BYTE DSTATUS;

typedef enum {
	RES_OK     = 0,
	RES_ERROR  = 1,
	RES_WRPRT  = 2,
	RES_NOTRDY = 3,
	RES_PARERR = 4,
} DRESULT;

#define STA_NOINIT			0x01
#define STA_NODISK			0x02
#define STA_PROTECT			0x04

#define CTRL_SYNC			0
#define GET_SECTOR_COUNT	1
#define GET_SECTOR_SIZE		2
#define GET_BLOCK_SIZE		3

DSTATUS disk_initialize(BYTE pdrv);
DSTATUS disk_status(BYTE pdrv);
DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count);
DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff);

#endif
