/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 Compact 64 contributors */
SECTIONS
{
    . = 0x20000000;
    .all : {
        fast_start = .;
        *(.time_critical.*)
        fast_end = .;
        *(.text .text.*)
        *(.rodata .rodata.*)
        *(.data .data.*)
        . = ALIGN(4);
        *(.bss .bss.* COMMON)
        LONG(0)
        . = ALIGN(4);
    }
    /DISCARD/ : { *(.ARM.exidx* .ARM.extab*) }
}
