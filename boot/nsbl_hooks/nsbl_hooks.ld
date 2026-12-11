/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Linker script for GameOS NSKBL hook image at 0x51200000
 *
 * Copyright (C) 2026 shoui520
 */

ENTRY(hooks_vector_table)
SECTIONS {
    . = 0x51200000;
    .text : {
        *(.text.entry)
        *(.text*)
        *(.rodata*)
    }
    . = ALIGN(16);
    .data : {
        *(.data*)
    }
    . = ALIGN(16);
    .bss : {
        *(.bss*)
        *(COMMON)
    }
    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment) *(.note*) }
}
