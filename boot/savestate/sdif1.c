// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Bare-metal SDIF Port 1 (SD2Vita) polling and ADMA2 block driver
 *
 * Copyright (C) 2026 shoui520
 */

#include <stddef.h>
#include <stdint.h>

#include "../../include/gameos_savestate.h"
#include "hw_syscon.h"
#include "sdif1.h"

/* SDIF Port 1 (Game Card / SD2Vita) host controller registers */
#define SDIF1_REG_BASE				0xE0C00000u
#define SDIF1_PORT_IDX				1u

/* Pervasive registers for SDIF Port 1 */
#define PERV_RESET_SDIF1			0xE31010A4u
#define PERV_GATE_SDIF1				0xE31020A4u
#define PERV_MISC_SDIF_CFG_1		0x114u
#define PERV_MISC_SDIF_VOLT			0x124u
#define PERV_MISC_HW_INFO_0			0x300u
#define PERV_MISC_SDIF_MODE			0x310u

#define HW_REV_MASK					0x0001FF00u
#define HW_REV_VITA_1000			0x00000000u
#define HW_REV_VITA_2000			0x00000100u
#define SYSCON_REV_SPLIT			0x00800000u

/* SDHC Present State bits */
#define SDHC_STATE_CMD_INHIBIT		0x00000001u
#define SDHC_STATE_DAT_INHIBIT		0x00000002u
#define SDHC_STATE_BUF_WR_EN		0x00000400u
#define SDHC_STATE_BUF_RD_EN		0x00000800u
#define SDHC_STATE_CARD_INSERTED	0x00010000u
#define SDHC_STATE_CARD_STABLE		0x00020000u

/* SDHC Host/Power/Clock/Reset register values */
#define SDHC_HOST_BUS_4BIT			0x02u
#define SDHC_HOST_HIGH_SPEED		0x04u
#define SDHC_HOST_DMA_MASK			0x18u
#define SDHC_HOST_DMA_ADMA2_32		0x10u

#define SDHC_PWR_3V3_ON				0x0Fu		/* 3.3V (0x0E) | Bus Power (0x01) */

#define SDHC_CLK_INT_EN				0x0001u
#define SDHC_CLK_INT_STABLE			0x0002u
#define SDHC_CLK_SD_EN				0x0004u
#define SDHC_CLK_DIV_256			0x8001u		/* 187.5 kHz */
#define SDHC_CLK_DIV_128			0x4001u		/* 375 kHz */
#define SDHC_CLK_DIV_2				0x0101u		/* 24 MHz */
#define SDHC_CLK_DIV_1				0x0001u		/* 48 MHz (HS) */

#define SDHC_TIMEOUT_MAX			14u
#define SDHC_SWRESET_ALL			0x01u
#define SDHC_SWRESET_CMD			0x02u
#define SDHC_SWRESET_DAT			0x04u

/* SDHC Normal / Error Interrupt Status bits */
#define SDHC_INT_CMD_COMPLETE		0x0001u
#define SDHC_INT_XFER_COMPLETE		0x0002u
#define SDHC_INT_BUF_WR_READY		0x0010u
#define SDHC_INT_BUF_RD_READY		0x0020u
#define SDHC_INT_ERROR				0x8000u
#define SDHC_INT_NORMAL_MASK		0x00FBu
#define SDHC_INT_ERROR_MASK			0x037Fu

/* SDHC Command Flags */
#define SDHC_CMD_RESP_NONE			0x00u
#define SDHC_CMD_RESP_R2			0x09u		/* 136-bit + CRC */
#define SDHC_CMD_RESP_R3			0x02u		/* 48-bit, no CRC/index */
#define SDHC_CMD_RESP_R1			0x1Au		/* 48-bit + CRC + index */
#define SDHC_CMD_RESP_R1B			0x1Bu		/* 48-bit busy + CRC + index */
#define SDHC_CMD_DATA_PRESENT		0x20u

/* SDHC Transfer Mode bits */
#define SDHC_XFER_DMA_EN			0x0001u
#define SDHC_XFER_BLKCNT_EN			0x0002u
#define SDHC_XFER_AUTO_CMD12		0x0004u
#define SDHC_XFER_DIR_READ			0x0010u
#define SDHC_XFER_MULTI_BLK			0x0020u

/* ADMA2 32-bit descriptor attributes & chunk cap */
#define ADMA2_ATTR_TRAN_VALID		0x0021u
#define ADMA2_ATTR_END				0x0002u
#define ADMA2_MAX_DESC_BYTES		32768u		/* 32 KiB per entry (avoids 0=64K quirk) */
#define ADMA2_MAX_ENTRIES			2048u

/* SD Card commands and status masks */
#define SD_CMD_GO_IDLE				0u
#define SD_CMD_ALL_SEND_CID			2u
#define SD_CMD_SEND_RCA				3u
#define SD_CMD_SWITCH_FUNC			6u
#define SD_CMD_SELECT_CARD			7u
#define SD_CMD_SEND_IF_COND			8u
#define SD_CMD_SEND_CSD				9u
#define SD_CMD_SEND_STATUS			13u
#define SD_CMD_SET_BLOCKLEN			16u
#define SD_CMD_READ_SINGLE			17u
#define SD_CMD_READ_MULTI			18u
#define SD_CMD_WRITE_SINGLE			24u
#define SD_CMD_WRITE_MULTI			25u
#define SD_CMD_APP_CMD				55u

#define SD_ACMD_SET_BUS_WIDTH		6u
#define SD_ACMD_SD_SEND_OP_COND		41u
#define SD_ACMD_SET_CLR_CARD_DET	42u
#define SD_ACMD_SEND_SCR			51u

#define SD_OCR_HCS					0x40000000u
#define SD_OCR_READY				0x80000000u
#define SD_OCR_3V2_3V4				0x00300000u
#define SD_R1_ERR_MASK				0xFDFFE008u
#define SD_R1_APP_CMD				0x00000020u
#define SD_R1_STATE_MASK			0x00001E00u
#define SD_R1_STATE_TRAN			0x00000800u
#define SD_IF_COND_ARG				0x000001AAu
#define SD_SWITCH_CHECK_HS			0x00FFFFF1u
#define SD_SWITCH_ENABLE_HS			0x80FFFFF1u

#define SD_POLL_TIMEOUT_US			3000000u
#define SD_ACMD41_RETRIES			200u
#define SD_DMA_MAX_SECTORS			(GAMEOS_SS_DMA_BUF_SIZE / GAMEOS_SS_SECTOR_SIZE)
#define SD_PIO_MAX_SECTORS			256u

typedef struct SdhcRegs {
	uint32_t dma_addr;
	uint16_t block_size;
	uint16_t block_count;
	uint32_t argument;
	uint16_t transfer_mode;
	uint16_t command;
	uint32_t response[4];
	uint32_t buffer_data;
	uint32_t present_state;
	uint8_t  host_control;
	uint8_t  power_control;
	uint8_t  block_gap_control;
	uint8_t  wakeup_control;
	uint16_t clock_control;
	uint8_t  timeout_control;
	uint8_t  software_reset;
	uint16_t normal_int_stat;
	uint16_t error_int_stat;
	uint16_t normal_int_en;
	uint16_t error_int_en;
	uint16_t normal_sig_en;
	uint16_t error_sig_en;
	uint16_t autocmd12_err;
	uint16_t host_control2;
	uint32_t capabilities;
	uint32_t capabilities_hi;
	uint32_t max_current;
	uint32_t max_current_hi;
	uint16_t force_autocmd12_err;
	uint16_t force_error_int;
	uint8_t  adma_err_stat;
	uint8_t  reserved_adma[3];
	uint32_t adma_sys_addr;
	uint32_t adma_sys_addr_hi;
} SdhcRegs;

typedef struct SdhcAdmaDesc {
	uint16_t attr;
	uint16_t len;
	uint32_t addr;
} SdhcAdmaDesc;

static volatile SdhcRegs *const g_regs = (volatile SdhcRegs *)SDIF1_REG_BASE;

static uint16_t g_card_rca          = 0;
static int      g_card_high_cap     = 0;
static uint32_t g_card_sector_count = 0;
static int      g_use_pio           = 0;
static int      g_adma_verified     = 0;
static uint32_t g_diag_stage        = 0;
static uint32_t g_diag_estat        = 0;
static uint32_t g_diag_adma_err     = 0;
static uint32_t g_diag_pstate       = 0;

static inline void sdif_dsb(void)
{
	__asm__ volatile("dsb sy" ::: "memory");
}

static void sdif_local_memcpy(void *dst, const void *src, uint32_t n)
{
	uint32_t *d32       = (uint32_t *)dst;
	const uint32_t *s32 = (const uint32_t *)src;

	if (((uintptr_t)dst | (uintptr_t)src | n) % 4u == 0u) {
		uint32_t words = n >> 2;
		while (words--)
			*d32++ = *s32++;
		return;
	}

	uint8_t *d       = (uint8_t *)dst;
	const uint8_t *s = (const uint8_t *)src;
	while (n--)
		*d++ = *s++;
}

static int sdif_wait_inhibit_clear(int need_dat)
{
	uint32_t mask  = SDHC_STATE_CMD_INHIBIT | (need_dat ? SDHC_STATE_DAT_INHIBIT : 0u);
	uint32_t start = hw_time_us();

	while (g_regs->present_state & mask) {
		if ((uint32_t)(hw_time_us() - start) > SD_POLL_TIMEOUT_US)
			return SDIF1_ERR_TIMEOUT;
	}

	return SDIF1_OK;
}

static void sdif_recover_lines(uint16_t err)
{
	if (err & 0x000Fu) {
		g_regs->software_reset = SDHC_SWRESET_CMD;
		while (g_regs->software_reset & SDHC_SWRESET_CMD)
			;
	}
	if (err & 0x0370u) {
		g_regs->software_reset = SDHC_SWRESET_DAT;
		while (g_regs->software_reset & SDHC_SWRESET_DAT)
			;
	}
	g_regs->error_int_stat  = g_regs->error_int_stat;
	g_regs->normal_int_stat = g_regs->normal_int_stat;
	sdif_dsb();
}

static int sdif_set_clock(uint16_t clk_val, int high_speed)
{
	g_regs->clock_control = 0u;
	sdif_dsb();
	g_regs->clock_control = clk_val;

	uint32_t start = hw_time_us();
	while ((g_regs->clock_control & SDHC_CLK_INT_STABLE) == 0u) {
		if ((uint32_t)(hw_time_us() - start) > 500000u)
			return SDIF1_ERR_TIMEOUT;
	}

	if (high_speed)
		g_regs->host_control |= SDHC_HOST_HIGH_SPEED;
	else
		g_regs->host_control &= (uint8_t)~SDHC_HOST_HIGH_SPEED;

	sdif_dsb();
	return SDIF1_OK;
}

static int sdif_send_cmd(
	uint8_t cmd,
	uint32_t arg,
	uint8_t resp_flags,
	uint32_t resp_out[4])
{
	int wait_busy = (resp_flags == SDHC_CMD_RESP_R1B);

	g_regs->clock_control |= SDHC_CLK_SD_EN;
	sdif_dsb();

	int ret = sdif_wait_inhibit_clear(wait_busy);
	if (ret < 0)
		goto out;

	g_regs->normal_int_stat = SDHC_INT_NORMAL_MASK;
	g_regs->error_int_stat  = SDHC_INT_ERROR_MASK;
	g_regs->transfer_mode   = 0u;
	g_regs->argument        = arg;
	sdif_dsb();
	g_regs->command         = (uint16_t)(((uint16_t)cmd << 8) | resp_flags);

	uint32_t start = hw_time_us();
	for (;;) {
		uint16_t nstat = g_regs->normal_int_stat;
		uint16_t estat = g_regs->error_int_stat;

		if (estat || (nstat & SDHC_INT_ERROR)) {
			g_diag_estat  = estat;
			g_diag_pstate = g_regs->present_state;
			sdif_recover_lines(estat);
			ret = SDIF1_ERR_CMD;
			goto out;
		}
		if (nstat & SDHC_INT_CMD_COMPLETE) {
			g_regs->normal_int_stat = SDHC_INT_CMD_COMPLETE;
			break;
		}
		if ((uint32_t)(hw_time_us() - start) > SD_POLL_TIMEOUT_US) {
			sdif_recover_lines(0x000Fu);
			ret = SDIF1_ERR_TIMEOUT;
			goto out;
		}
	}

	if (wait_busy) {
		start = hw_time_us();
		for (;;) {
			uint16_t nstat = g_regs->normal_int_stat;
			uint16_t estat = g_regs->error_int_stat;

			if (estat || (nstat & SDHC_INT_ERROR)) {
				sdif_recover_lines(estat);
				ret = SDIF1_ERR_CMD;
				goto out;
			}
			if (nstat & SDHC_INT_XFER_COMPLETE) {
				g_regs->normal_int_stat = SDHC_INT_XFER_COMPLETE;
				break;
			}
			if ((uint32_t)(hw_time_us() - start) > SD_POLL_TIMEOUT_US) {
				sdif_recover_lines(0x007Fu);
				ret = SDIF1_ERR_TIMEOUT;
				goto out;
			}
		}
	}

	if (resp_out) {
		if (resp_flags == SDHC_CMD_RESP_R2) {
			uint32_t r0 = g_regs->response[0];
			uint32_t r1 = g_regs->response[1];
			uint32_t r2 = g_regs->response[2];
			uint32_t r3 = g_regs->response[3];
			resp_out[0] = r0 << 8;
			resp_out[1] = (r1 << 8) | (r0 >> 24);
			resp_out[2] = (r2 << 8) | (r1 >> 24);
			resp_out[3] = (r3 << 8) | (r2 >> 24);
		} else {
			resp_out[0] = g_regs->response[0];
		}
	}

	ret = SDIF1_OK;

out:
	g_regs->clock_control &= (uint16_t)~SDHC_CLK_SD_EN;
	sdif_dsb();
	return ret;
}

static int sdif_send_pio_read(
	uint8_t cmd,
	uint32_t arg,
	uint16_t byte_len,
	uint8_t *dst)
{
	g_regs->clock_control |= SDHC_CLK_SD_EN;
	sdif_dsb();

	int ret = sdif_wait_inhibit_clear(1);
	if (ret < 0)
		goto out;

	g_regs->normal_int_stat = SDHC_INT_NORMAL_MASK;
	g_regs->error_int_stat  = SDHC_INT_ERROR_MASK;
	g_regs->host_control   &= (uint8_t)~SDHC_HOST_DMA_MASK;
	g_regs->timeout_control = SDHC_TIMEOUT_MAX;
	g_regs->block_size      = byte_len;
	g_regs->block_count     = 0u;
	g_regs->argument        = arg;
	g_regs->transfer_mode   = SDHC_XFER_DIR_READ;
	sdif_dsb();
	g_regs->command         = (uint16_t)(((uint16_t)cmd << 8) | SDHC_CMD_RESP_R1 | SDHC_CMD_DATA_PRESENT);

	uint32_t start = hw_time_us();
	for (;;) {
		uint16_t nstat = g_regs->normal_int_stat;
		uint16_t estat = g_regs->error_int_stat;

		if (estat || (nstat & SDHC_INT_ERROR)) {
			sdif_recover_lines(estat);
			ret = SDIF1_ERR_DATA;
			goto out;
		}
		if (nstat & SDHC_INT_BUF_RD_READY) {
			g_regs->normal_int_stat = SDHC_INT_BUF_RD_READY;
			break;
		}
		if ((uint32_t)(hw_time_us() - start) > SD_POLL_TIMEOUT_US) {
			sdif_recover_lines(0x007Fu);
			ret = SDIF1_ERR_TIMEOUT;
			goto out;
		}
	}

	while ((g_regs->present_state & SDHC_STATE_BUF_RD_EN) == 0u)
		;

	for (uint16_t off = 0; off < byte_len; off = (uint16_t)(off + 4u)) {
		uint32_t w = g_regs->buffer_data;
		dst[off + 0u] = (uint8_t)(w & 0xFFu);
		dst[off + 1u] = (uint8_t)((w >> 8) & 0xFFu);
		dst[off + 2u] = (uint8_t)((w >> 16) & 0xFFu);
		dst[off + 3u] = (uint8_t)((w >> 24) & 0xFFu);
	}

	start = hw_time_us();
	for (;;) {
		uint16_t nstat = g_regs->normal_int_stat;
		uint16_t estat = g_regs->error_int_stat;

		if (estat || (nstat & SDHC_INT_ERROR)) {
			sdif_recover_lines(estat);
			ret = SDIF1_ERR_DATA;
			goto out;
		}
		if (nstat & SDHC_INT_XFER_COMPLETE) {
			g_regs->normal_int_stat = SDHC_INT_XFER_COMPLETE | SDHC_INT_CMD_COMPLETE;
			break;
		}
		if ((uint32_t)(hw_time_us() - start) > SD_POLL_TIMEOUT_US) {
			sdif_recover_lines(0x007Fu);
			ret = SDIF1_ERR_TIMEOUT;
			goto out;
		}
	}

	ret = SDIF1_OK;

out:
	g_regs->clock_control &= (uint16_t)~SDHC_CLK_SD_EN;
	sdif_dsb();
	return ret;
}

static int sdif_send_acmd(
	uint8_t acmd,
	uint32_t arg,
	uint8_t resp_flags,
	uint32_t resp_out[4])
{
	uint32_t r[4];
	int ret = sdif_send_cmd(SD_CMD_APP_CMD, (uint32_t)g_card_rca << 16, SDHC_CMD_RESP_R1, r);
	if (ret < 0)
		return ret;
	if ((r[0] & SD_R1_APP_CMD) == 0u)
		return SDIF1_ERR_CMD;

	return sdif_send_cmd(acmd, arg, resp_flags, resp_out);
}

static int sdif_adma_transfer(uint32_t lba, uint32_t count, uint32_t buf_pa, int is_write)
{
	if (count == 0u || count > 0xFFFFu)
		return SDIF1_ERR_BAD_ARG;

	/* Populate non-cacheable ADMA2 descriptor chain */
	volatile SdhcAdmaDesc *desc = (volatile SdhcAdmaDesc *)GAMEOS_SS_ADMA_DESC_PA;
	uint32_t remaining = count * GAMEOS_SS_SECTOR_SIZE;
	uint32_t cur_pa    = buf_pa;
	uint32_t entries   = 0;

	while (remaining > 0u) {
		if (entries >= ADMA2_MAX_ENTRIES)
			return SDIF1_ERR_BAD_ARG;

		uint32_t chunk = (remaining > ADMA2_MAX_DESC_BYTES)
			? ADMA2_MAX_DESC_BYTES
			: remaining;

		desc[entries].addr = cur_pa;
		desc[entries].len  = (uint16_t)chunk;
		desc[entries].attr = ADMA2_ATTR_TRAN_VALID;

		cur_pa    += chunk;
		remaining -= chunk;
		entries++;
	}

	desc[entries - 1u].attr = (uint16_t)(ADMA2_ATTR_TRAN_VALID | ADMA2_ATTR_END);
	sdif_dsb();

	uint8_t cmd;
	uint16_t xfer_mode = SDHC_XFER_DMA_EN | SDHC_XFER_BLKCNT_EN;

	if (!is_write)
		xfer_mode |= SDHC_XFER_DIR_READ;

	if (count > 1u) {
		cmd        = is_write ? SD_CMD_WRITE_MULTI : SD_CMD_READ_MULTI;
		xfer_mode |= SDHC_XFER_MULTI_BLK | SDHC_XFER_AUTO_CMD12;
	} else {
		cmd        = is_write ? SD_CMD_WRITE_SINGLE : SD_CMD_READ_SINGLE;
	}

	uint32_t card_arg = g_card_high_cap ? lba : (lba * GAMEOS_SS_SECTOR_SIZE);

	g_regs->clock_control |= SDHC_CLK_SD_EN;
	sdif_dsb();

	int ret = sdif_wait_inhibit_clear(1);
	if (ret < 0)
		goto out;

	g_regs->normal_int_stat = SDHC_INT_NORMAL_MASK;
	g_regs->error_int_stat  = SDHC_INT_ERROR_MASK;
	g_regs->timeout_control = SDHC_TIMEOUT_MAX;
	g_regs->host_control    = (uint8_t)((g_regs->host_control & ~SDHC_HOST_DMA_MASK) |
	                                     SDHC_HOST_DMA_ADMA2_32);
	g_regs->block_size      = GAMEOS_SS_SECTOR_SIZE;
	g_regs->block_count     = (uint16_t)count;
	g_regs->adma_sys_addr   = GAMEOS_SS_ADMA_DESC_PA;
	g_regs->argument        = card_arg;
	g_regs->transfer_mode   = xfer_mode;
	sdif_dsb();
	g_regs->command         = (uint16_t)(((uint16_t)cmd << 8) | SDHC_CMD_RESP_R1 | SDHC_CMD_DATA_PRESENT);

	int cmd_done = 0;
	int xfer_done = 0;
	uint32_t start = hw_time_us();

	while (!cmd_done || !xfer_done) {
		uint16_t nstat = g_regs->normal_int_stat;
		uint16_t estat = g_regs->error_int_stat;

		if (estat || (nstat & SDHC_INT_ERROR)) {
			g_diag_estat    = estat;
			g_diag_adma_err = g_regs->adma_err_stat;
			g_diag_pstate   = g_regs->present_state;
			sdif_recover_lines(estat);
			ret = (estat & 0x0200u) ? SDIF1_ERR_ADMA : SDIF1_ERR_DATA;
			goto out;
		}
		if (nstat & SDHC_INT_CMD_COMPLETE) {
			g_regs->normal_int_stat = SDHC_INT_CMD_COMPLETE;
			cmd_done = 1;
		}
		if (nstat & SDHC_INT_XFER_COMPLETE) {
			g_regs->normal_int_stat = SDHC_INT_XFER_COMPLETE;
			xfer_done = 1;
		}
		if ((uint32_t)(hw_time_us() - start) > SD_POLL_TIMEOUT_US) {
			sdif_recover_lines(0x037Fu);
			ret = SDIF1_ERR_TIMEOUT;
			goto out;
		}
	}

	ret = SDIF1_OK;

out:
	g_regs->clock_control &= (uint16_t)~SDHC_CLK_SD_EN;
	sdif_dsb();
	return ret;
}

static int sdif_pio_transfer(uint32_t lba, uint32_t count, void *buf, int is_write)
{
	if (count == 0u || count > 0xFFFFu)
		return SDIF1_ERR_BAD_ARG;

	uint8_t cmd;
	uint16_t xfer_mode = SDHC_XFER_BLKCNT_EN;

	if (!is_write)
		xfer_mode |= SDHC_XFER_DIR_READ;

	if (count > 1u) {
		cmd        = is_write ? SD_CMD_WRITE_MULTI : SD_CMD_READ_MULTI;
		xfer_mode |= SDHC_XFER_MULTI_BLK | SDHC_XFER_AUTO_CMD12;
	} else {
		cmd        = is_write ? SD_CMD_WRITE_SINGLE : SD_CMD_READ_SINGLE;
	}

	uint32_t card_arg = g_card_high_cap ? lba : (lba * GAMEOS_SS_SECTOR_SIZE);

	g_regs->clock_control |= SDHC_CLK_SD_EN;
	sdif_dsb();

	int ret = sdif_wait_inhibit_clear(1);
	if (ret < 0)
		goto out;

	g_regs->normal_int_stat = SDHC_INT_NORMAL_MASK;
	g_regs->error_int_stat  = SDHC_INT_ERROR_MASK;
	g_regs->timeout_control = SDHC_TIMEOUT_MAX;
	g_regs->host_control   &= (uint8_t)~SDHC_HOST_DMA_MASK;
	g_regs->block_size      = GAMEOS_SS_SECTOR_SIZE;
	g_regs->block_count     = (uint16_t)count;
	g_regs->argument        = card_arg;
	g_regs->transfer_mode   = xfer_mode;
	sdif_dsb();
	g_regs->command         = (uint16_t)(((uint16_t)cmd << 8) | SDHC_CMD_RESP_R1 | SDHC_CMD_DATA_PRESENT);

	uint16_t ready_bit = is_write ? SDHC_INT_BUF_WR_READY : SDHC_INT_BUF_RD_READY;
	uint32_t en_bit    = is_write ? SDHC_STATE_BUF_WR_EN  : SDHC_STATE_BUF_RD_EN;
	uint8_t *p         = (uint8_t *)buf;
	int aligned        = (((uintptr_t)p & 3u) == 0u);

	for (uint32_t blk = 0; blk < count; blk++) {
		uint32_t start = hw_time_us();
		for (;;) {
			uint16_t nstat = g_regs->normal_int_stat;
			uint16_t estat = g_regs->error_int_stat;

			if (estat || (nstat & SDHC_INT_ERROR)) {
				g_diag_estat  = estat;
				g_diag_pstate = g_regs->present_state;
				sdif_recover_lines(estat);
				ret = SDIF1_ERR_DATA;
				goto out;
			}
			if ((nstat & ready_bit) || (g_regs->present_state & en_bit)) {
				if (nstat & ready_bit)
					g_regs->normal_int_stat = ready_bit;
				break;
			}
			if ((uint32_t)(hw_time_us() - start) > SD_POLL_TIMEOUT_US) {
				g_diag_pstate = g_regs->present_state;
				sdif_recover_lines(0x037Fu);
				ret = SDIF1_ERR_TIMEOUT;
				goto out;
			}
		}

		while ((g_regs->present_state & en_bit) == 0u)
			;

		if (is_write) {
			if (aligned) {
				const uint32_t *w = (const uint32_t *)p;
				for (uint32_t i = 0; i < GAMEOS_SS_SECTOR_SIZE / 4u; i++)
					g_regs->buffer_data = w[i];
			} else {
				for (uint32_t off = 0; off < GAMEOS_SS_SECTOR_SIZE; off += 4u) {
					g_regs->buffer_data =
						(uint32_t)p[off + 0u] |
						((uint32_t)p[off + 1u] << 8) |
						((uint32_t)p[off + 2u] << 16) |
						((uint32_t)p[off + 3u] << 24);
				}
			}
		} else {
			if (aligned) {
				uint32_t *w = (uint32_t *)p;
				for (uint32_t i = 0; i < GAMEOS_SS_SECTOR_SIZE / 4u; i++)
					w[i] = g_regs->buffer_data;
			} else {
				for (uint32_t off = 0; off < GAMEOS_SS_SECTOR_SIZE; off += 4u) {
					uint32_t w = g_regs->buffer_data;
					p[off + 0u] = (uint8_t)(w & 0xFFu);
					p[off + 1u] = (uint8_t)((w >> 8) & 0xFFu);
					p[off + 2u] = (uint8_t)((w >> 16) & 0xFFu);
					p[off + 3u] = (uint8_t)((w >> 24) & 0xFFu);
				}
			}
		}

		p += GAMEOS_SS_SECTOR_SIZE;
	}

	uint32_t start = hw_time_us();
	for (;;) {
		uint16_t nstat = g_regs->normal_int_stat;
		uint16_t estat = g_regs->error_int_stat;

		if (estat || (nstat & SDHC_INT_ERROR)) {
			g_diag_estat  = estat;
			g_diag_pstate = g_regs->present_state;
			sdif_recover_lines(estat);
			ret = SDIF1_ERR_DATA;
			goto out;
		}
		if (nstat & SDHC_INT_XFER_COMPLETE) {
			g_regs->normal_int_stat = SDHC_INT_XFER_COMPLETE | SDHC_INT_CMD_COMPLETE;
			break;
		}
		if ((uint32_t)(hw_time_us() - start) > SD_POLL_TIMEOUT_US) {
			g_diag_pstate = g_regs->present_state;
			sdif_recover_lines(0x037Fu);
			ret = SDIF1_ERR_TIMEOUT;
			goto out;
		}
	}

	ret = SDIF1_OK;

out:
	g_regs->clock_control &= (uint16_t)~SDHC_CLK_SD_EN;
	sdif_dsb();
	return ret;
}

static void sdif_wait_card_ready_for_write(void)
{
	uint32_t resp[4];
	uint32_t start = hw_time_us();

	while ((uint32_t)(hw_time_us() - start) < SD_POLL_TIMEOUT_US) {
		if (sdif_send_cmd(SD_CMD_SEND_STATUS, (uint32_t)g_card_rca << 16, SDHC_CMD_RESP_R1, resp) == SDIF1_OK) {
			if ((resp[0] & SD_R1_STATE_MASK) == SD_R1_STATE_TRAN)
				break;
		}
		hw_delay_us(50u);
	}
}

static void sdif_pervasive_bringup(int is_dolce, uint32_t hardware_info)
{
	uint32_t rev = hw_pervasive_read_misc(PERV_MISC_HW_INFO_0) & HW_REV_MASK;

	if (rev == HW_REV_VITA_1000) {
		hw_pervasive_write_misc(PERV_MISC_SDIF_CFG_1, is_dolce ? 0u : 0x200u);
	} else if (rev == HW_REV_VITA_2000) {
		uint32_t mode = ((hardware_info & 0x00FF0000u) < SYSCON_REV_SPLIT) ? 2u : 3u;
		uint32_t reg  = hw_pervasive_read_misc(PERV_MISC_SDIF_MODE);
		reg = (reg & ~(7u << (SDIF1_PORT_IDX * 8u))) | (mode << (SDIF1_PORT_IDX * 8u));
		hw_pervasive_write_misc(PERV_MISC_SDIF_MODE, reg);
	}

	hw_pervasive_or(PERV_RESET_SDIF1, 1u);
	hw_pervasive_bic(PERV_RESET_SDIF1, 1u);
	hw_pervasive_or(PERV_GATE_SDIF1, 1u);

	/* Port 1 operates at 3.3V (clear 1.8V voltage bit) */
	uint32_t volt = hw_pervasive_read_misc(PERV_MISC_SDIF_VOLT);
	hw_pervasive_write_misc(PERV_MISC_SDIF_VOLT, volt & ~(1u << SDIF1_PORT_IDX));
}

static void sdif_parse_csd(const uint32_t csd_words[4])
{
	const uint8_t *csd = (const uint8_t *)csd_words;
	uint8_t csd_ver    = (uint8_t)((csd[15] >> 6) & 3u);

	if (csd_ver == 1u) {
		/* SDHC/SDXC CSD v2.0: C_SIZE is bits [69:48] -> csd[6], csd[7], csd[8][5:0] */
		uint32_t c_size = ((uint32_t)(csd[8] & 0x3Fu) << 16) |
		                  ((uint32_t)csd[7] << 8) |
		                  (uint32_t)csd[6];
		g_card_sector_count = (c_size + 1u) << 10;
	} else {
		/* SDSC CSD v1.0: READ_BL_LEN [83:80], C_SIZE [73:62], C_SIZE_MULT [49:47] */
		uint32_t read_bl_len = csd[10] & 0x0Fu;
		uint32_t c_size      = ((uint32_t)(csd[9] & 0x03u) << 10) |
		                       ((uint32_t)csd[8] << 2) |
		                       ((uint32_t)csd[7] >> 6);
		uint32_t c_size_mult = ((uint32_t)(csd[6] & 0x03u) << 1) |
		                       ((uint32_t)csd[5] >> 7);
		uint32_t blocks      = (c_size + 1u) << (c_size_mult + 2u);
		g_card_sector_count  = (blocks << read_bl_len) >> 9;
	}
}

int sdif1_init(int is_dolce, uint32_t hardware_info)
{
	g_card_rca          = 0;
	g_card_high_cap     = 0;
	g_card_sector_count = 0;
	g_use_pio           = 0;
	g_adma_verified     = 0;
	g_diag_stage        = 1u;
	g_diag_estat        = 0u;
	g_diag_adma_err     = 0u;
	g_diag_pstate       = 0u;

	/* Configure SDIF1 clocks/reset first, then power GameCard / SD2Vita slot */
	sdif_pervasive_bringup(is_dolce, hardware_info);
	hw_syscon_sd_power(1);

	g_regs->software_reset = SDHC_SWRESET_ALL;
	while (g_regs->software_reset & SDHC_SWRESET_ALL)
		;

	g_regs->timeout_control = SDHC_TIMEOUT_MAX;

	for (uint32_t tries = 0; tries < 200u; tries++) {
		if (g_regs->present_state & SDHC_STATE_CARD_STABLE)
			break;
		hw_delay_us(1000u);
	}

	/* Pure polling mode: enable status bits, keep IRQ signal lines masked */
	g_regs->normal_int_en   = 0u;
	g_regs->error_int_en    = 0u;
	g_regs->normal_sig_en   = 0u;
	g_regs->error_sig_en    = 0u;
	g_regs->normal_int_stat = g_regs->normal_int_stat;
	g_regs->error_int_stat  = g_regs->error_int_stat;
	g_regs->normal_int_en   = SDHC_INT_NORMAL_MASK;
	g_regs->error_int_en    = SDHC_INT_ERROR_MASK;
	sdif_dsb();

	g_diag_pstate = g_regs->present_state;
	if ((g_diag_pstate & SDHC_STATE_CARD_INSERTED) == 0u)
		return SDIF1_ERR_NO_CARD;

	/* Bus power 3.3V ON and initial identification clock */
	g_diag_stage = 2u;
	g_regs->power_control = SDHC_PWR_3V3_ON;
	g_regs->host_control  = 0u;
	int ret = sdif_set_clock(SDHC_CLK_DIV_256, 0);
	if (ret < 0)
		return ret;

	hw_delay_us(5000u);

	/* CMD0: GO_IDLE_STATE */
	g_diag_stage = 3u;
	ret = sdif_send_cmd(SD_CMD_GO_IDLE, 0u, SDHC_CMD_RESP_NONE, NULL);
	if (ret < 0)
		return ret;

	ret = sdif_set_clock(SDHC_CLK_DIV_128, 0);
	if (ret < 0)
		return ret;

	/* CMD8: SEND_IF_COND (SD v2.0+ check) */
	g_diag_stage = 4u;
	uint32_t resp[4];
	int is_v2 = 0;
	if (sdif_send_cmd(SD_CMD_SEND_IF_COND, SD_IF_COND_ARG, SDHC_CMD_RESP_R1, resp) == SDIF1_OK) {
		if ((resp[0] & 0xFFu) == 0xAAu)
			is_v2 = 1;
	}

	/* Inquiry ACMD41(0) matching Sony card_cmd.c, then power-up loop */
	g_diag_stage = 5u;
	uint32_t volt_window = SD_OCR_3V2_3V4;
	if (sdif_send_acmd(SD_ACMD_SD_SEND_OP_COND, 0u, SDHC_CMD_RESP_R3, resp) == SDIF1_OK) {
		if (resp[0] & SD_OCR_3V2_3V4)
			volt_window = resp[0] & SD_OCR_3V2_3V4;
	}

	g_diag_stage = 6u;
	uint32_t acmd41_arg = volt_window | (is_v2 ? SD_OCR_HCS : 0u);
	uint32_t ocr        = 0;

	for (uint32_t i = 0; i < SD_ACMD41_RETRIES; i++) {
		ret = sdif_send_acmd(SD_ACMD_SD_SEND_OP_COND, acmd41_arg, SDHC_CMD_RESP_R3, resp);
		if (ret < 0)
			return SDIF1_ERR_CARD_INIT;

		ocr = resp[0];
		if (ocr & SD_OCR_READY)
			break;

		hw_delay_us(10000u);
	}

	if ((ocr & SD_OCR_READY) == 0u)
		return SDIF1_ERR_CARD_INIT;

	g_card_high_cap = ((ocr & SD_OCR_HCS) != 0u) ? 1 : 0;

	/* CMD2: ALL_SEND_CID */
	g_diag_stage = 7u;
	ret = sdif_send_cmd(SD_CMD_ALL_SEND_CID, 0u, SDHC_CMD_RESP_R2, resp);
	if (ret < 0)
		return SDIF1_ERR_CARD_INIT;

	/* CMD3: SEND_RELATIVE_ADDR */
	g_diag_stage = 8u;
	for (int attempt = 0; attempt < 2; attempt++) {
		ret = sdif_send_cmd(SD_CMD_SEND_RCA, 0u, SDHC_CMD_RESP_R1, resp);
		if (ret < 0)
			return SDIF1_ERR_CARD_INIT;
		g_card_rca = (uint16_t)(resp[0] >> 16);
		if (g_card_rca != 0u)
			break;
	}
	if (g_card_rca == 0u)
		return SDIF1_ERR_CARD_INIT;

	/* CMD9: SEND_CSD (while deselected) */
	g_diag_stage = 9u;
	uint32_t csd[4];
	ret = sdif_send_cmd(SD_CMD_SEND_CSD, (uint32_t)g_card_rca << 16, SDHC_CMD_RESP_R2, csd);
	if (ret < 0)
		return SDIF1_ERR_CARD_INIT;
	sdif_parse_csd(csd);

	/* CMD7: SELECT_CARD */
	g_diag_stage = 10u;
	ret = sdif_send_cmd(SD_CMD_SELECT_CARD, (uint32_t)g_card_rca << 16, SDHC_CMD_RESP_R1B, resp);
	if (ret < 0)
		return SDIF1_ERR_CARD_INIT;

	/* ACMD42: Disconnect internal 50k pull-up resistor on DAT3 */
	(void)sdif_send_acmd(SD_ACMD_SET_CLR_CARD_DET, 0u, SDHC_CMD_RESP_R1, resp);

	/* Read 8-byte SCR via CMD55 + ACMD51 to check 4-bit bus support */
	uint8_t scr[8] = {0};
	int supports_4bit = 0;
	if (sdif_send_cmd(SD_CMD_APP_CMD, (uint32_t)g_card_rca << 16, SDHC_CMD_RESP_R1, resp) == SDIF1_OK) {
		if (sdif_send_pio_read(SD_ACMD_SEND_SCR, 0u, 8u, scr) == SDIF1_OK)
			supports_4bit = ((scr[1] & 0x04u) != 0u);
	}

	/* CMD16: SET_BLOCKLEN = 512 */
	g_diag_stage = 11u;
	ret = sdif_send_cmd(SD_CMD_SET_BLOCKLEN, GAMEOS_SS_SECTOR_SIZE, SDHC_CMD_RESP_R1, resp);
	if (ret < 0)
		return SDIF1_ERR_CARD_INIT;

	/* Negotiate 50 MHz High Speed (48 MHz controller clock) if supported, else 24 MHz */
	g_diag_stage = 12u;
	int hs_enabled = 0;
	uint8_t sw_buf[64];
	if (sdif_send_pio_read(SD_CMD_SWITCH_FUNC, SD_SWITCH_CHECK_HS, 64u, sw_buf) == SDIF1_OK) {
		if (sw_buf[13] & 0x02u) {
			if (sdif_send_pio_read(SD_CMD_SWITCH_FUNC, SD_SWITCH_ENABLE_HS, 64u, sw_buf) == SDIF1_OK) {
				if ((sw_buf[16] & 0x0Fu) == 1u) {
					if (sdif_set_clock(SDHC_CLK_DIV_1, 1) == SDIF1_OK)
						hs_enabled = 1;
				}
			}
		}
	}

	if (!hs_enabled) {
		ret = sdif_set_clock(SDHC_CLK_DIV_2, 0);
		if (ret < 0)
			return ret;
	}

	/* Switch to 4-bit SD bus width */
	if (supports_4bit) {
		if (sdif_send_acmd(SD_ACMD_SET_BUS_WIDTH, 2u, SDHC_CMD_RESP_R1, resp) == SDIF1_OK) {
			g_regs->host_control |= SDHC_HOST_BUS_4BIT;
			sdif_dsb();
		}
	}

	g_diag_stage = 13u;
	return SDIF1_OK;
}

void sdif1_deinit(void)
{
	/* Clean hardware teardown so resumed SceSdif/SceSdstor sees a fresh slot */
	g_regs->clock_control = 0u;
	g_regs->host_control  = 0u;
	g_regs->power_control = 0u;
	sdif_dsb();

	hw_pervasive_or(PERV_RESET_SDIF1, 1u);
	hw_pervasive_bic(PERV_GATE_SDIF1, 1u);
	hw_syscon_sd_power(0);

	g_card_rca          = 0;
	g_card_high_cap     = 0;
	g_card_sector_count = 0;
}

uint32_t sdif1_get_sector_count(void)
{
	return g_card_sector_count;
}

void sdif1_get_diag(uint32_t *out_reg0, uint32_t *out_reg1)
{
	if (out_reg0)
		*out_reg0 = (g_diag_stage << 24) | ((g_diag_adma_err & 0xFFu) << 16) | (g_diag_estat & 0xFFFFu);
	if (out_reg1)
		*out_reg1 = ((uint32_t)(g_use_pio ? 1u : 0u) << 31) | (g_diag_pstate & 0x7FFFFFFFu);
}

static int is_in_nc_dma_buf(uintptr_t addr, uint32_t bytes)
{
	if (addr < GAMEOS_SS_DMA_BUF_PA)
		return 0;
	if (addr + bytes > GAMEOS_SS_DMA_BUF_PA + GAMEOS_SS_DMA_BUF_SIZE)
		return 0;
	return ((addr & 3u) == 0u);
}

int sdif1_read_sectors(uint32_t lba, uint32_t count, void *dst)
{
	uint8_t *out = (uint8_t *)dst;

	while (count > 0u) {
		uint32_t max_chunk = g_use_pio ? SD_PIO_MAX_SECTORS : SD_DMA_MAX_SECTORS;
		uint32_t chunk     = (count > max_chunk) ? max_chunk : count;
		uint32_t bytes     = chunk * GAMEOS_SS_SECTOR_SIZE;

		if (!g_use_pio) {
			uintptr_t va = (uintptr_t)out;
			int direct   = is_in_nc_dma_buf(va, bytes);
			uint32_t pa  = direct ? (uint32_t)va : GAMEOS_SS_DMA_BUF_PA;

			int ret = sdif_adma_transfer(lba, chunk, pa, 0);
			if (ret == SDIF1_ERR_ADMA || (ret < 0 && !g_adma_verified)) {
				/* Compat SRAM unreachable by SDIF1 ADMA2 master: switch to PIO */
				g_use_pio = 1;
				continue;
			}
			if (ret < 0)
				return ret;
			g_adma_verified = 1;
			if (!direct)
				sdif_local_memcpy(out, (const void *)GAMEOS_SS_DMA_BUF_PA, bytes);
		} else {
			int ret = sdif_pio_transfer(lba, chunk, out, 0);
			if (ret < 0)
				return ret;
		}

		lba   += chunk;
		out   += bytes;
		count -= chunk;
	}

	return SDIF1_OK;
}

int sdif1_write_sectors(uint32_t lba, uint32_t count, const void *src)
{
	const uint8_t *in = (const uint8_t *)src;

	while (count > 0u) {
		uint32_t max_chunk = g_use_pio ? SD_PIO_MAX_SECTORS : SD_DMA_MAX_SECTORS;
		uint32_t chunk     = (count > max_chunk) ? max_chunk : count;
		uint32_t bytes     = chunk * GAMEOS_SS_SECTOR_SIZE;

		if (!g_use_pio) {
			uintptr_t va = (uintptr_t)in;
			uint32_t pa  = GAMEOS_SS_DMA_BUF_PA;

			if (is_in_nc_dma_buf(va, bytes)) {
				pa = (uint32_t)va;
			} else {
				sdif_local_memcpy((void *)GAMEOS_SS_DMA_BUF_PA, in, bytes);
				sdif_dsb();
			}

			int ret = sdif_adma_transfer(lba, chunk, pa, 1);
			if (ret == SDIF1_ERR_ADMA || (ret < 0 && !g_adma_verified)) {
				g_use_pio = 1;
				continue;
			}
			if (ret < 0)
				return ret;
			g_adma_verified = 1;
		} else {
			int ret = sdif_pio_transfer(lba, chunk, (void *)in, 1);
			if (ret < 0)
				return ret;
		}

		sdif_wait_card_ready_for_write();

		lba   += chunk;
		in    += bytes;
		count -= chunk;
	}

	return SDIF1_OK;
}
