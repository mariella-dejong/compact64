/* SPDX-License-Identifier: Apache-2.0
   SPDX-FileCopyrightText: 2026 Compact 64 contributors

   The program in the target's RAM (#343): one piece that SWD can write, with
   its zeroed data in it. The size is SWF_CODE_SIZE. */
MEMORY { ram (rwx) : ORIGIN = 0x20000000, LENGTH = 0x1000 }
SECTIONS {
    .image : {
        KEEP(*(.entry))
        *(.text* .rodata* .data* .bss* COMMON)
        . = ALIGN(4);
    } > ram
    /DISCARD/ : { *(.ARM.* .comment .note*) }
}
ENTRY(entry)
