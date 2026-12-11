/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Linker script for bare-metal save-state payload in Compat SRAM
 *
 * Copyright (C) 2026 shoui520
 */

ENTRY(_start)

MEMORY
{
	SRAM (rwx) : ORIGIN = 0x1C000000, LENGTH = 0x00080000
}

SECTIONS
{
	.text 0x1C000000 : {
		*(.text.start)
		*(.text .text.*)
		. = ALIGN(4);
	} > SRAM

	.rodata : {
		*(.rodata .rodata.*)
		. = ALIGN(4);
	} > SRAM

	.data : {
		*(.data .data.*)
		. = ALIGN(4);
	} > SRAM

	.bss (NOLOAD) : {
		. = ALIGN(8);
		__bss_start = .;
		*(.bss .bss.* COMMON)
		. = ALIGN(8);
		__bss_end = .;
	} > SRAM

	/DISCARD/ : {
		*(.ARM.exidx* .ARM.extab* .comment .note* .eh_frame*)
	}
}
