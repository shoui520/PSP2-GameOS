/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Bare-metal Syscon and peripheral control interface
 *
 * Copyright (C) 2026 shoui520
 */

#pragma once

#include <stdint.h>

#define HW_GPIO_PORT_GAMECARD_LED	6u

uint32_t hw_time_us(void);
void     hw_delay_us(uint32_t us);

void     hw_pervasive_or(uint32_t addr, uint32_t mask);
void     hw_pervasive_bic(uint32_t addr, uint32_t mask);
uint32_t hw_pervasive_read_misc(uint32_t offset);
void     hw_pervasive_write_misc(uint32_t offset, uint32_t value);

void     hw_syscon_init(void);
uint32_t hw_syscon_get_version(void);
void     hw_syscon_sd_power(int enable);
void     hw_syscon_gc_led(int on);
void     hw_syscon_cold_reset(void);
