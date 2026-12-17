/* SPDX-License-Identifier: BSD-3-Clause */
/* copy the kernel to its final address, then long mode -> 32-bit protected mode with paging off, then straight into the kernel's multiboot2 entry:
 * eax = 0x36d76289, ebx = info, flat segments, interrupts off. Copied below 4 GiB by uefi.c and patched through tramp_*. */
    .text
    .code64
    .globl tramp_start, tramp_end, tramp_gdtr, tramp_entry, tramp_info, tramp_nseg, tramp_segs, tramp_test

/* copies every segment from its scratch buffer to its final address and zeroes the .bss, using only registers:
 * no stack, no call, because the final range may well contain the firmware's stack.   table entry: src, dst, filesz, memsz */
    .macro COPY_SEGMENTS
    cld
    leaq    tramp_segs(%rip), %r8
    movl    tramp_nseg(%rip), %r9d
1:  testl   %r9d, %r9d
    jz      2f
    movq    0(%r8), %rsi
    movq    8(%r8), %rdi
    movq    16(%r8), %rcx
    movq    24(%r8), %rdx
    subq    %rcx, %rdx                  /* bss bytes */
    rep movsb
    movq    %rdx, %rcx
    xorl    %eax, %eax
    rep stosb
    addq    $32, %r8
    decl    %r9d
    jmp     1b
2:
    .endm

tramp_start:
    cli
    COPY_SEGMENTS
    lgdt    tramp_gdtr(%rip)
    movl    tramp_entry(%rip), %esi
    movl    tramp_info(%rip), %ebx
    pushq   $0x08
    leaq    compat(%rip), %rax
    pushq   %rax
    lretq
    .code32
compat:
    movw    $0x10, %ax
    movw    %ax, %ds
    movw    %ax, %es
    movw    %ax, %fs
    movw    %ax, %gs
    movw    %ax, %ss
    movl    %cr0, %eax
    andl    $0x7FFFFFFF, %eax           /* paging off: leaves long mode */
    movl    %eax, %cr0
    movl    $0xC0000080, %ecx           /* EFER.LME off */
    rdmsr
    andl    $0xFFFFFEFF, %eax
    wrmsr
    movl    %cr4, %eax                  /* PAE and PGE off, the kernel turns what it wants back on */
    andl    $0xFFFFFF5F, %eax
    movl    %eax, %cr4
    movl    $0x36d76289, %eax
    jmp     *%esi
    .code64
tramp_test:                             /* host test entry (never used on the machine): only the copy, then back to the caller */
    COPY_SEGMENTS
    ret
    .balign 8
tramp_gdt:
    .quad   0
    .quad   0x00CF9B000000FFFF          /* 0x08 32-bit code */
    .quad   0x00CF93000000FFFF          /* 0x10 data */
tramp_gdtr:
    .word   23
    .quad   0                           /* patched: address of tramp_gdt in the copy */
    .balign 8
tramp_entry: .long 0
tramp_info:  .long 0
tramp_nseg:  .long 0
    .balign 8
tramp_segs:  .skip 32 * 8
tramp_end:
