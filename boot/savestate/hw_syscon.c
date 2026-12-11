// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Bare-metal SPI0, GPIO, Pervasive, and Syscon hardware helpers
 *
 * Copyright (C) 2026 shoui520
 */

#include <stdint.h>

#include "hw_syscon.h"

#define REG32(addr)					(*(volatile uint32_t *)(uintptr_t)(addr))

/* Hardware MMIO bases */
#define SYSTIME_LO_ADDR				0xE20B6000u
#define GPIO0_BASE_ADDR				0xE20A0000u
#define SPI0_BASE_ADDR				0xE0A00000u

#define PERVASIVE_MISC_BASE			0xE3100000u
#define PERVASIVE_RESET_BASE		0xE3101000u
#define PERVASIVE_GATE_BASE			0xE3102000u

#define PERV_OFF_GPIO				0x100u
#define PERV_OFF_SPI0				0x104u
#define PERV_MISC_OFF_GAMECARD		0x194u

/* GPIO0 ports & register indices */
#define GPIO_PORT_SYSCON_OUT		3u
#define GPIO_PORT_SYSCON_IN			4u
#define GPIO_MODE_INPUT				0u
#define GPIO_MODE_OUTPUT			1u
#define GPIO_INTR_MODE_FALLING		3u

#define GPIO_REG_DIR				0x00u
#define GPIO_REG_SET				0x02u
#define GPIO_REG_CLEAR				0x03u
#define GPIO_REG_INTR_MODE_BASE		0x05u
#define GPIO_REG_INTR_MASK_0		0x07u
#define GPIO_REG_INTR_SYNC			0x0Du
#define GPIO_REG_INTR_STAT_0		0x0Eu

/* SPI0 register indices */
#define SPI_REG_RX					0x00u
#define SPI_REG_TX					0x01u
#define SPI_REG_CTRL				0x02u
#define SPI_REG_ENABLE				0x04u
#define SPI_REG_MODE				0x08u
#define SPI_REG_FIFO_CLEAR			0x09u
#define SPI_REG_RX_AVAIL			0x0Au
#define SPI_REG_STATUS				0x0Bu
#define SPI_FIFO_CLEAR_VAL			0x0600u

/* Syscon packet format & command IDs */
#define SYSCON_PKT_BYTES			32u
#define SYSCON_TX_CMD_LO			0u
#define SYSCON_TX_CMD_HI			1u
#define SYSCON_TX_LEN				2u
#define SYSCON_TX_DATA(i)			(3u + (i))
#define SYSCON_RX_LEN				2u
#define SYSCON_RX_RES				3u
#define SYSCON_RX_DATA				4u

#define SYSCON_RES_BUSY_80			0x80u
#define SYSCON_RES_BUSY_81			0x81u

#define SYSCON_CMD_GET_VER			0x0001u
#define SYSCON_CMD_LINK_CFG			0x0080u
#define SYSCON_CMD_WRITE_SCRATCH	0x0091u
#define SYSCON_CMD_CTRL_SD_POWER	0x0888u
#define SYSCON_CMD_CTRL_LED			0x0891u

#define SYSCON_VER_V2_MIN			0x01000003u
#define SYSCON_VER_V1_MIN			0x00070501u
#define SYSCON_LED_GC_MASK			0xC0u

/* TrustZone secure monitor power call (sceSysconSetPowerMode) */
#define MONCALL_SYSCON_POWER_MODE	0x011Au
#define SYSCON_POWER_MODE_RESET		2u

typedef struct SysconPacket {
	uint8_t tx[SYSCON_PKT_BYTES];
	uint8_t rx[SYSCON_PKT_BYTES];
} SysconPacket;

static uint32_t g_syscon_version = 0;

static inline void hw_dmb(void)
{
	__asm__ volatile("dmb sy" ::: "memory");
}

static inline void hw_dsb(void)
{
	__asm__ volatile("dsb sy" ::: "memory");
}

uint32_t hw_time_us(void)
{
	return REG32(SYSTIME_LO_ADDR);
}

void hw_delay_us(uint32_t us)
{
	uint32_t start = hw_time_us();
	while ((uint32_t)(hw_time_us() - start) < us)
		;
}

void hw_pervasive_or(uint32_t addr, uint32_t mask)
{
	uint32_t val = REG32(addr) | mask;
	REG32(addr) = val;
	hw_dmb();
	(void)REG32(addr);
	hw_dsb();
}

void hw_pervasive_bic(uint32_t addr, uint32_t mask)
{
	uint32_t val = REG32(addr) & ~mask;
	REG32(addr) = val;
	hw_dmb();
	(void)REG32(addr);
	hw_dsb();
}

uint32_t hw_pervasive_read_misc(uint32_t offset)
{
	return REG32(PERVASIVE_MISC_BASE + offset);
}

void hw_pervasive_write_misc(uint32_t offset, uint32_t value)
{
	REG32(PERVASIVE_MISC_BASE + offset) = value;
	hw_dmb();
}

static void gpio0_set_mode(uint32_t port, uint32_t mode)
{
	volatile uint32_t *regs = (volatile uint32_t *)GPIO0_BASE_ADDR;
	regs[GPIO_REG_DIR] = (regs[GPIO_REG_DIR] & ~(1u << port)) | (mode << port);
	hw_dmb();
}

static void gpio0_set(uint32_t port)
{
	volatile uint32_t *regs = (volatile uint32_t *)GPIO0_BASE_ADDR;
	regs[GPIO_REG_SET] |= (1u << port);
	(void)regs[GPIO_REG_INTR_SYNC];
	hw_dsb();
}

static void gpio0_clear(uint32_t port)
{
	volatile uint32_t *regs = (volatile uint32_t *)GPIO0_BASE_ADDR;
	regs[GPIO_REG_CLEAR] |= (1u << port);
	(void)regs[GPIO_REG_INTR_SYNC];
	hw_dsb();
}

static void gpio0_set_intr_mode(uint32_t port, uint32_t mode)
{
	volatile uint32_t *regs = (volatile uint32_t *)GPIO0_BASE_ADDR;
	uint32_t reg = GPIO_REG_INTR_MODE_BASE + (port / 15u);
	uint32_t off = 2u * (port % 15u);
	regs[reg] = (regs[reg] & ~(3u << off)) | (mode << off);
	hw_dmb();
}

static uint32_t gpio0_pending_mask(void)
{
	volatile uint32_t *regs = (volatile uint32_t *)GPIO0_BASE_ADDR;
	uint32_t acc = 0;

	for (uint32_t i = 0; i < 5u; i++)
		acc |= regs[GPIO_REG_INTR_STAT_0 + i] & ~regs[GPIO_REG_INTR_MASK_0 + i];

	return acc;
}

static void gpio0_wait_and_ack(uint32_t port)
{
	volatile uint32_t *regs = (volatile uint32_t *)GPIO0_BASE_ADDR;
	uint32_t mask = 1u << port;

	while ((gpio0_pending_mask() & mask) == 0u)
		;

	for (uint32_t i = 0; i < 5u; i++)
		regs[GPIO_REG_INTR_STAT_0 + i] = mask;

	hw_dsb();
}

static void spi0_init(void)
{
	volatile uint32_t *regs = (volatile uint32_t *)SPI0_BASE_ADDR;

	hw_pervasive_or(PERVASIVE_GATE_BASE + PERV_OFF_GPIO, 1u);
	hw_pervasive_bic(PERVASIVE_RESET_BASE + PERV_OFF_GPIO, 1u);
	hw_pervasive_or(PERVASIVE_GATE_BASE + PERV_OFF_SPI0, 1u);
	hw_pervasive_bic(PERVASIVE_RESET_BASE + PERV_OFF_SPI0, 1u);

	regs[SPI_REG_MODE] = 0u;
	(void)regs[SPI_REG_MODE];
	hw_dsb();
}

static void syscon_send_raw(SysconPacket *pkt)
{
	volatile uint32_t *regs = (volatile uint32_t *)SPI0_BASE_ADDR;
	uint32_t total = (uint32_t)pkt->tx[SYSCON_TX_LEN] + 3u;

	gpio0_clear(GPIO_PORT_SYSCON_OUT);

	while (regs[SPI_REG_RX_AVAIL])
		(void)regs[SPI_REG_RX];

	(void)regs[SPI_REG_STATUS];
	regs[SPI_REG_FIFO_CLEAR] = SPI_FIFO_CLEAR_VAL;

	for (uint32_t i = 0; i < total; i += 2u)
		regs[SPI_REG_TX] = ((uint32_t)pkt->tx[i + 1u] << 8) | pkt->tx[i];

	regs[SPI_REG_CTRL]   = 0u;
	regs[SPI_REG_ENABLE] = 1u;
	(void)regs[SPI_REG_ENABLE];
	hw_dsb();

	gpio0_set(GPIO_PORT_SYSCON_OUT);
}

static uint8_t syscon_recv_raw(SysconPacket *pkt)
{
	volatile uint32_t *regs = (volatile uint32_t *)SPI0_BASE_ADDR;
	uint32_t i = 0;

	gpio0_wait_and_ack(GPIO_PORT_SYSCON_IN);

	while (regs[SPI_REG_RX_AVAIL] && i + 1u < SYSCON_PKT_BYTES) {
		uint32_t word = regs[SPI_REG_RX];
		pkt->rx[i]      = (uint8_t)(word & 0xFFu);
		pkt->rx[i + 1u] = (uint8_t)((word >> 8) & 0xFFu);
		i += 2u;
	}

	regs[SPI_REG_ENABLE] = 0u;
	(void)regs[SPI_REG_ENABLE];
	hw_dsb();

	gpio0_clear(GPIO_PORT_SYSCON_OUT);
	return pkt->rx[SYSCON_RX_RES];
}

static void syscon_read_u32(uint16_t cmd, uint32_t *out)
{
	SysconPacket pkt;
	for (uint32_t i = 0; i < SYSCON_PKT_BYTES; i++) {
		pkt.tx[i] = 0xFFu;
		pkt.rx[i] = 0xFFu;
	}

	pkt.tx[SYSCON_TX_CMD_LO] = (uint8_t)(cmd & 0xFFu);
	pkt.tx[SYSCON_TX_CMD_HI] = (uint8_t)((cmd >> 8) & 0xFFu);
	pkt.tx[SYSCON_TX_LEN]    = 1u;
	pkt.tx[3]                = (uint8_t)~(pkt.tx[0] + pkt.tx[1] + pkt.tx[2]);

	syscon_send_raw(&pkt);
	syscon_recv_raw(&pkt);

	uint32_t n = pkt.rx[SYSCON_RX_LEN];
	if (n < 2u)
		n = 2u;
	n -= 2u;
	if (n > sizeof(uint32_t))
		n = sizeof(uint32_t);

	uint32_t val = 0;
	for (uint32_t i = 0; i < n; i++)
		val |= (uint32_t)pkt.rx[SYSCON_RX_DATA + i] << (8u * i);

	*out = val;
}

static void syscon_write_bytes(uint16_t cmd, const uint8_t *payload, uint32_t payload_len)
{
	SysconPacket pkt;
	uint32_t length = payload_len + 1u;

	pkt.tx[SYSCON_TX_CMD_LO] = (uint8_t)(cmd & 0xFFu);
	pkt.tx[SYSCON_TX_CMD_HI] = (uint8_t)((cmd >> 8) & 0xFFu);
	pkt.tx[SYSCON_TX_LEN]    = (uint8_t)length;

	for (uint32_t i = 0; i < payload_len; i++)
		pkt.tx[SYSCON_TX_DATA(i)] = payload[i];

	uint8_t hash = 0;
	for (uint32_t i = 0; i < length + 2u; i++)
		hash = (uint8_t)(hash + pkt.tx[i]);

	pkt.tx[2u + length] = (uint8_t)~hash;
	for (uint32_t i = 3u + length; i < SYSCON_PKT_BYTES; i++)
		pkt.tx[i] = 0xFFu;

	uint8_t res;
	do {
		for (uint32_t i = 0; i < SYSCON_PKT_BYTES; i++)
			pkt.rx[i] = 0xFFu;

		syscon_send_raw(&pkt);
		res = syscon_recv_raw(&pkt);
	} while (res == SYSCON_RES_BUSY_80 || res == SYSCON_RES_BUSY_81);
}

static void syscon_write_u32(uint16_t cmd, uint32_t data, uint32_t payload_len)
{
	uint8_t buf[4] = {
		(uint8_t)(data & 0xFFu),
		(uint8_t)((data >> 8) & 0xFFu),
		(uint8_t)((data >> 16) & 0xFFu),
		(uint8_t)((data >> 24) & 0xFFu),
	};
	syscon_write_bytes(cmd, buf, payload_len);
}

void hw_syscon_init(void)
{
	spi0_init();

	gpio0_set_mode(GPIO_PORT_SYSCON_OUT, GPIO_MODE_OUTPUT);
	gpio0_set_mode(GPIO_PORT_SYSCON_IN,  GPIO_MODE_INPUT);
	gpio0_set_intr_mode(GPIO_PORT_SYSCON_IN, GPIO_INTR_MODE_FALLING);

	syscon_read_u32(SYSCON_CMD_GET_VER, &g_syscon_version);

	if (g_syscon_version > SYSCON_VER_V2_MIN)
		syscon_write_u32(SYSCON_CMD_LINK_CFG, 0x12u, 2u);
	else if (g_syscon_version > SYSCON_VER_V1_MIN)
		syscon_write_u32(SYSCON_CMD_LINK_CFG, 0x02u, 2u);

	/* Enable GameCard LED output pin */
	syscon_write_u32(SYSCON_CMD_CTRL_LED, SYSCON_LED_GC_MASK, 1u);
	gpio0_set_mode(HW_GPIO_PORT_GAMECARD_LED, GPIO_MODE_OUTPUT);
}

uint32_t hw_syscon_get_version(void)
{
	return g_syscon_version;
}

void hw_syscon_sd_power(int enable)
{
	if (enable) {
		syscon_write_u32(SYSCON_CMD_CTRL_SD_POWER, 1u, 1u);
		hw_pervasive_bic(PERVASIVE_MISC_BASE + PERV_MISC_OFF_GAMECARD, 1u);
		hw_delay_us(15000u);
	} else {
		hw_pervasive_or(PERVASIVE_MISC_BASE + PERV_MISC_OFF_GAMECARD, 1u);
		syscon_write_u32(SYSCON_CMD_CTRL_SD_POWER, 0u, 1u);
		hw_delay_us(5000u);
	}
}

void hw_syscon_gc_led(int on)
{
	if (on)
		gpio0_set(HW_GPIO_PORT_GAMECARD_LED);
	else
		gpio0_clear(HW_GPIO_PORT_GAMECARD_LED);
}

void hw_syscon_cold_reset(void)
{
	/* Clear scratchpad offset 0x0C (4 bytes = 0) so SKBL performs a cold boot */
	uint8_t zero_sp[7] = { 0x0Cu, 0x00u, 0x04u, 0x00u, 0x00u, 0x00u, 0x00u };
	syscon_write_bytes(SYSCON_CMD_WRITE_SCRATCH, zero_sp, sizeof(zero_sp));

	/* Request hardware cold reset via TrustZone SMC 0x11a (sceSysconSetPowerMode(2, 0)) */
	register uint32_t r0  __asm__("r0")  = SYSCON_POWER_MODE_RESET;
	register uint32_t r1  __asm__("r1")  = 0u;
	register uint32_t r12 __asm__("r12") = MONCALL_SYSCON_POWER_MODE;
	__asm__ volatile("smc #0" : "+r"(r0) : "r"(r1), "r"(r12) : "memory");

	for (;;)
		__asm__ volatile("wfi");
}
