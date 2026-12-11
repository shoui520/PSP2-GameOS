/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Linker script for ARMv7 4-core warm-reset trampolines
 *
 * Copyright (C) 2026 shoui520
 */

ENTRY(_start)
SECTIONS {
    . = 0x00000000;
    .text : {
        *(.text.start)
        *(.text*)
        *(.rodata*)
    }
    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment) *(.note*) }
}
