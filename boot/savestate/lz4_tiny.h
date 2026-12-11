/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Bare-metal LZ4 block codec and CRC32 interface
 *
 * Copyright (C) 2026 shoui520
 */

#pragma once

#include <stdint.h>

#define LZ4_HASH_LOG				13u
#define LZ4_HASH_ENTRIES			(1u << LZ4_HASH_LOG)	/* 8192 x uint16_t = 16 KiB */
#define LZ4_COMPRESS_BOUND(n)		((n) + ((n) / 255u) + 16u)

uint32_t lz4_compress_block(
	const uint8_t *src,
	uint32_t src_len,
	uint8_t *dst,
	uint32_t dst_cap,
	uint16_t hash_table[LZ4_HASH_ENTRIES]);

int lz4_decompress_block(
	const uint8_t *src,
	uint32_t src_len,
	uint8_t *dst,
	uint32_t dst_len);

uint32_t crc32_update(uint32_t crc, const void *data, uint32_t len);
