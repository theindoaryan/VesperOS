/* SPDX-License-Identifier: BSD-3-Clause */
/* VesperBoot stage 1: the MBR boot code (at most 424 bytes, the partition table is written around it by the installer).
 * Loads stage 2 (sectors s2_lba .. s2_lba+s2_count-1, patched in by the installer) to 0x0000:0x8000 with INT 13h extensions,
 * 32 sectors at a time, and jumps to it with DL = boot drive. */
    .code16
    .section .text
    .globl _start
_start:
    cli
    xorw    %ax, %ax
    movw    %ax, %ds
    movw    %ax, %es
    movw    %ax, %ss
    movw    $0x7C00, %sp
    sti
    cld
    movb    %dl, boot_drive
    movzwl  s2_count, %eax
    movl    %eax, rem
    movl    s2_lba, %eax
    movl    %eax, cur
load:
    movl    rem, %ecx
    testl   %ecx, %ecx
    jz      run
    movl    $32, %ebx
    cmpl    %ebx, %ecx
    jae     1f
    movl    %ecx, %ebx
1:  movw    %bx, chunk
    movw    %bx, dap_count
    movl    cur, %eax
    movl    %eax, dap_lba
    movw    $dap, %si
    movb    $0x42, %ah
    movb    boot_drive, %dl
    int     $0x13
    jc      fail
    movzwl  chunk, %ebx
    addl    %ebx, cur
    subl    %ebx, rem
    shlw    $5, %bx                    /* sectors * 512 / 16 = paragraphs */
    addw    %bx, dap_seg
    jmp     load
run:
    movb    boot_drive, %dl
    xorb    %dh, %dh                   /* DH = 0: booted from a hard disk */
    ljmp    $0x0000, $0x8000
fail:
    movw    $msg, %si
2:  lodsb
    testb   %al, %al
    jz      3f
    movb    $0x0E, %ah
    movw    $7, %bx
    int     $0x10
    jmp     2b
3:  hlt
    jmp     3b

msg:        .asciz "VesperBoot: cannot read stage 2"
boot_drive: .byte 0
chunk:      .word 0
rem:        .long 0
cur:        .long 0
    .balign 4
dap:        .byte 0x10, 0
dap_count:  .word 0
            .word 0
dap_seg:    .word 0x0800
dap_lba:    .long 0, 0

    . = _start + 0x1A8
    .ascii  "VBS1"                      /* signature the installer checks */
s2_lba:     .long 1                     /* 0x1AC */
s2_count:   .word 0                     /* 0x1B0, patched */
    . = _start + 0x1B8
    . = _start + 510
    .word   0xAA55
