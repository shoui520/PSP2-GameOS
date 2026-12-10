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
