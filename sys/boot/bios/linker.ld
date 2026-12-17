/* SPDX-License-Identifier: BSD-3-Clause */
OUTPUT_FORMAT(binary)
ENTRY(_start16)
SECTIONS
{
    . = 0x8000;
    .text   : { *(.text.start) *(.text .text.*) }
    .rodata : { *(.rodata .rodata.*) }
    .data   : { *(.data .data.*) }
    . = ALIGN(4);
    __bss_start = .;
    .bss    : { *(.bss .bss.*) *(COMMON) }
    __bss_end = .;
    /DISCARD/ : { *(.comment) *(.eh_frame*) *(.note*) }
}
