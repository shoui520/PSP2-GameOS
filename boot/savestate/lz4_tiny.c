// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Bare-metal LZ4 block compressor, decompressor, and IEEE CRC32
 *
 * Copyright (C) 2026 shoui520
 */

#include <stdint.h>

#include "lz4_tiny.h"

#define LZ4_MIN_MATCH				4u
#define LZ4_LAST_LITERALS			5u
#define LZ4_MFLIMIT					12u
#define LZ4_MAX_DISTANCE			65535u
#define LZ4_RUN_MASK				0x0Fu
#define LZ4_ML_MASK					0x0Fu
#define LZ4_HASH_MULT				2654435761u
#define LZ4_SKIP_TRIGGER			6u

#define CRC32_POLY					0xEDB88320u

static inline uint32_t load_u32(const uint8_t *p)
{
	uint32_t v;
	__builtin_memcpy(&v, p, sizeof(v));
	return v;
}

static inline void store_u16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xFFu);
	p[1] = (uint8_t)(v >> 8);
}

static inline uint32_t lz4_hash4(uint32_t seq)
{
	return (seq * LZ4_HASH_MULT) >> (32u - LZ4_HASH_LOG);
}

static void copy_bytes(uint8_t *dst, const uint8_t *src, uint32_t len)
{
	while (len >= 4u) {
		uint32_t v;
		__builtin_memcpy(&v, src, sizeof(v));
		__builtin_memcpy(dst, &v, sizeof(v));
		dst += 4u;
		src += 4u;
		len -= 4u;
	}
	while (len--)
		*dst++ = *src++;
}

uint32_t lz4_compress_block(
	const uint8_t *src,
	uint32_t src_len,
	uint8_t *dst,
	uint32_t dst_cap,
	uint16_t hash_table[LZ4_HASH_ENTRIES])
{
	if (src_len == 0u || src_len > 65536u)
		return 0u;

	for (uint32_t i = 0; i < LZ4_HASH_ENTRIES; i++)
		hash_table[i] = 0u;

	const uint8_t *ip      = src;
	const uint8_t *anchor  = src;
	const uint8_t *iend    = src + src_len;
	const uint8_t *mflimit = (src_len > LZ4_MFLIMIT) ? (iend - LZ4_MFLIMIT) : src;
	const uint8_t *mlimit  = (src_len > LZ4_LAST_LITERALS) ? (iend - LZ4_LAST_LITERALS) : src;

	uint8_t *op            = dst;
	uint8_t *oend          = dst + dst_cap;

	if (src_len >= LZ4_MFLIMIT + 1u) {
		hash_table[lz4_hash4(load_u32(ip))] = 0u;
		ip++;

		for (;;) {
			const uint8_t *match;
			uint32_t step = 1u;
			uint32_t find_match_attempts = 1u << LZ4_SKIP_TRIGGER;

			/* Search for next 4-byte match */
			for (;;) {
				const uint8_t *next_ip = ip + step;
				if (next_ip > mflimit)
					goto emit_last_literals;

				uint32_t h   = lz4_hash4(load_u32(ip));
				uint32_t idx = hash_table[h];
				hash_table[h] = (uint16_t)(ip - src);

				match = src + idx;
				if (ip > match && (uint32_t)(ip - match) <= LZ4_MAX_DISTANCE &&
				    load_u32(match) == load_u32(ip))
					break;

				ip = next_ip;
				step = find_match_attempts++ >> LZ4_SKIP_TRIGGER;
			}

			/* Catch up backward to extend match start */
			while (ip > anchor && match > src && ip[-1] == match[-1]) {
				ip--;
				match--;
			}

			/* Encode literal run */
			uint32_t lit_len = (uint32_t)(ip - anchor);
			uint8_t *token   = op++;

			if (op + lit_len + (lit_len >> 8) + 8u > oend)
				return 0u;

			if (lit_len >= LZ4_RUN_MASK) {
				*token = (uint8_t)(LZ4_RUN_MASK << 4);
				uint32_t rem = lit_len - LZ4_RUN_MASK;
				while (rem >= 255u) {
					*op++ = 255u;
					rem -= 255u;
				}
				*op++ = (uint8_t)rem;
			} else {
				*token = (uint8_t)(lit_len << 4);
			}

			copy_bytes(op, anchor, lit_len);
			op += lit_len;

			for (;;) {
				/* Encode match offset */
				store_u16(op, (uint16_t)(ip - match));
				op += 2u;

				/* Count match length beyond 4-byte minimum */
				ip    += LZ4_MIN_MATCH;
				match += LZ4_MIN_MATCH;
				const uint8_t *match_start = ip;

				while (ip + 4u <= mlimit && load_u32(ip) == load_u32(match)) {
					ip    += 4u;
					match += 4u;
				}
				while (ip < mlimit && *ip == *match) {
					ip++;
					match++;
				}

				uint32_t ml = (uint32_t)(ip - match_start);
				if (op + (ml >> 8) + 6u > oend)
					return 0u;

				if (ml >= LZ4_ML_MASK) {
					*token |= LZ4_ML_MASK;
					uint32_t rem = ml - LZ4_ML_MASK;
					while (rem >= 255u) {
						*op++ = 255u;
						rem -= 255u;
					}
					*op++ = (uint8_t)rem;
				} else {
					*token |= (uint8_t)ml;
				}

				anchor = ip;
				if (ip > mflimit)
					goto emit_last_literals;

				/* Fill hash for position ip - 2 and try immediate next match */
				hash_table[lz4_hash4(load_u32(ip - 2))] = (uint16_t)((ip - 2) - src);

				uint32_t h   = lz4_hash4(load_u32(ip));
				uint32_t idx = hash_table[h];
				hash_table[h] = (uint16_t)(ip - src);

				match = src + idx;
				if (ip > match && (uint32_t)(ip - match) <= LZ4_MAX_DISTANCE &&
				    load_u32(match) == load_u32(ip)) {
					token = op++;
					*token = 0u;
					continue;
				}

				ip++;
				break;
			}
		}
	}

emit_last_literals:
	{
		uint32_t last_run = (uint32_t)(iend - anchor);
		if (op + 1u + last_run + (last_run + 255u - LZ4_RUN_MASK) / 255u > oend)
			return 0u;

		if (last_run >= LZ4_RUN_MASK) {
			*op++ = (uint8_t)(LZ4_RUN_MASK << 4);
			uint32_t rem = last_run - LZ4_RUN_MASK;
			while (rem >= 255u) {
				*op++ = 255u;
				rem -= 255u;
			}
			*op++ = (uint8_t)rem;
		} else {
			*op++ = (uint8_t)(last_run << 4);
		}

		copy_bytes(op, anchor, last_run);
		op += last_run;
	}

	return (uint32_t)(op - dst);
}

int lz4_decompress_block(
	const uint8_t *src,
	uint32_t src_len,
	uint8_t *dst,
	uint32_t dst_len)
{
	const uint8_t *ip   = src;
	const uint8_t *iend = src + src_len;
	uint8_t *op         = dst;
	uint8_t *oend       = dst + dst_len;

	while (ip < iend) {
		uint8_t token = *ip++;
		uint32_t lit_len = (uint32_t)(token >> 4);

		if (lit_len == LZ4_RUN_MASK) {
			uint8_t s;
			do {
				if (ip >= iend)
					return -1;
				s = *ip++;
				lit_len += s;
			} while (s == 255u);
		}

		if ((uint32_t)(iend - ip) < lit_len || (uint32_t)(oend - op) < lit_len)
			return -1;

		copy_bytes(op, ip, lit_len);
		ip += lit_len;
		op += lit_len;

		if (ip >= iend)
			break;

		if ((uint32_t)(iend - ip) < 2u)
			return -1;

		uint32_t offset = (uint32_t)ip[0] | ((uint32_t)ip[1] << 8);
		ip += 2u;

		if (offset == 0u || offset > (uint32_t)(op - dst))
			return -1;

		uint32_t match_len = (uint32_t)(token & LZ4_ML_MASK) + LZ4_MIN_MATCH;
		if ((token & LZ4_ML_MASK) == LZ4_ML_MASK) {
			uint8_t s;
			do {
				if (ip >= iend)
					return -1;
				s = *ip++;
				match_len += s;
			} while (s == 255u);
		}

		if ((uint32_t)(oend - op) < match_len)
			return -1;

		const uint8_t *match = op - offset;
		if (offset >= 4u) {
			while (match_len >= 4u) {
				uint32_t v;
				__builtin_memcpy(&v, match, sizeof(v));
				__builtin_memcpy(op, &v, sizeof(v));
				match += 4u;
				op    += 4u;
				match_len -= 4u;
			}
		}
		while (match_len--)
			*op++ = *match++;
	}

	return (op == oend) ? 0 : -1;
}

uint32_t crc32_update(uint32_t crc, const void *data, uint32_t len)
{
	static uint32_t s_table[256];
	static int      s_init = 0;

	if (!s_init) {
		for (uint32_t i = 0; i < 256u; i++) {
			uint32_t c = i;
			for (uint32_t b = 0; b < 8u; b++)
				c = (c & 1u) ? (CRC32_POLY ^ (c >> 1)) : (c >> 1);
			s_table[i] = c;
		}
		s_init = 1;
	}

	const uint8_t *p = (const uint8_t *)data;
	crc = ~crc;

	while (len--)
		crc = s_table[(crc ^ *p++) & 0xFFu] ^ (crc >> 8);

	return ~crc;
}
