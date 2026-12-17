/* SPDX-License-Identifier: BSD-3-Clause */
/* VesperBoot stage 1 for CDs: the El Torito no-emulation boot image's first sector (2048 bytes, loaded at 0x7C00 by the firmware).
 * The image file is this sector followed by stage 2. xorriso's -boot-info-table patches bytes 8..63 with the file's own location,
 * so we know where we are: the LBA (in 2048-byte sectors) of the image and its length. We read the rest of the file to 0x8000
 * and jump there with DL = the CD drive and DH = 1 ("booted from a CD"). */
    .code16
    .section .text
    .globl _start
_start:
    jmp     start
    nop
    . = _start + 8
bi_pvd:     .long 0                     /* LBA of the primary volume descriptor */
bi_file:    .long 0                     /* LBA of this boot image file */
bi_len:     .long 0                     /* its length in bytes */
bi_csum:    .long 0
bi_res:     .skip 40
    . = _start + 64
start:
    cli
    xorw    %ax, %ax
    movw    %ax, %ds
    movw    %ax, %es
    movw    %ax, %ss
    movw    $0x7C00, %sp
    sti
    cld
    movb    %dl, boot_drive
    movl    bi_len, %eax
    addl    $2047, %eax
    shrl    $11, %eax                   /* sectors in the whole file */
    decl    %eax                        /* minus this one */
    movl    %eax, rem
    movl    bi_file, %eax
    incl    %eax
    movl    %eax, cur
load:
    movl    rem, %ecx
    testl   %ecx, %ecx
    jz      run
    movl    $16, %ebx                   /* 16 sectors = 32 KiB per call */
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
    shlw    $7, %bx                     /* sectors * 2048 / 16 = paragraphs */
    addw    %bx, dap_seg
    jmp     load
run:
    movb    boot_drive, %dl
    movb    $1, %dh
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

msg:        .asciz "VesperBoot: cannot read the CD"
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
    . = _start + 2048
