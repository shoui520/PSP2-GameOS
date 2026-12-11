/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Bare-metal SDIF Port 1 (SD2Vita) driver interface
 *
 * Copyright (C) 2026 shoui520
 */

#pragma once

#include <stdint.h>

typedef enum Sdif1Err {
	SDIF1_OK             =  0,
	SDIF1_ERR_NO_CARD    = -1,
	SDIF1_ERR_TIMEOUT    = -2,
	SDIF1_ERR_CMD        = -3,
	SDIF1_ERR_DATA       = -4,
	SDIF1_ERR_ADMA       = -5,
	SDIF1_ERR_CARD_INIT  = -6,
	SDIF1_ERR_BAD_ARG    = -7,
} Sdif1Err;

int      sdif1_init(int is_dolce, uint32_t hardware_info);
void     sdif1_deinit(void);
uint32_t sdif1_get_sector_count(void);
void     sdif1_get_diag(uint32_t *out_reg0, uint32_t *out_reg1);

int      sdif1_read_sectors(uint32_t lba, uint32_t count, void *dst);
int      sdif1_write_sectors(uint32_t lba, uint32_t count, const void *src);
