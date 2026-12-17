/* SPDX-License-Identifier: BSD-3-Clause */
/* VesperBoot stage 2, entry and BIOS thunk. Linked at 0x8000 (below 64 KiB, so the real-mode part can address its own data).
 *   _start16: real mode -> A20 -> protected mode -> vb_bios_main(drive)
 *   bios_call(int, regs): protected mode -> real mode -> INT n -> back. Flat 4 GiB segments everywhere else. */
    .section .text.start, "ax"
    .code16
    .globl _start16
_start16:
    jmp     1f
    .balign 4
    .ascii  "VBS2"                      /* signature at offset 4, the installer checks it */
1:  cli
    xorw    %ax, %ax
    movw    %ax, %ds
    movw    %ax, %es
    movw    %ax, %ss
    movw    $0x7B00, %sp
    movb    %dl, boot_drive
    movb    %dh, boot_media             /* 0 = hard disk (MBR), 1 = CD (El Torito) */
    movw    $0x2401, %ax                /* A20 through the BIOS ... */
    int     $0x15
    inb     $0x92, %al                  /* ... and the fast gate */
    testb   $2, %al
    jnz     2f
    orb     $2, %al
    andb    $0xFE, %al
    outb    %al, $0x92
2:  cli
    lgdt    gdtr
    movl    %cr0, %eax
    orl     $1, %eax
    movl    %eax, %cr0
    ljmpl   $0x08, $pm_entry

    .code32
pm_entry:
    movw    $0x10, %ax
    movw    %ax, %ds
    movw    %ax, %es
    movw    %ax, %fs
    movw    %ax, %gs
    movw    %ax, %ss
    movl    $0x70000, %esp
    cld
    movl    $__bss_start, %edi          /* zero .bss */
    movl    $__bss_end, %ecx
    subl    %edi, %ecx
    shrl    $2, %ecx
    xorl    %eax, %eax
    rep stosl
    movzbl  boot_media, %eax
    pushl   %eax
    movzbl  boot_drive, %eax
    pushl   %eax
    call    vb_bios_main
1:  cli
    hlt
    jmp     1b

/* void bios_call(int intno, bios_regs_t *r)   r: eax ebx ecx edx esi edi ebp (7 x u32), ds es (u16), flags (u32) = 36 bytes */
    .globl bios_call
bios_call:
    pushl   %ebp
    pushl   %ebx
    pushl   %esi
    pushl   %edi
    movl    20(%esp), %eax
    movb    %al, rm_intno
    movl    24(%esp), %esi
    movl    %esi, caller_regs
    movl    $rm_regs, %edi
    movl    $9, %ecx
    cld
    rep movsl
    movl    %esp, saved_esp
    sidt    saved_idt
    lidt    rm_idtr
    ljmpl   $0x18, $pm16

    .code16
pm16:
    movw    $0x20, %ax                  /* 64 KiB data segments so the real-mode limits are right */
    movw    %ax, %ds
    movw    %ax, %es
    movw    %ax, %fs
    movw    %ax, %gs
    movw    %ax, %ss
    movl    %cr0, %eax
    andl    $0xFFFFFFFE, %eax
    movl    %eax, %cr0
    ljmpw   $0x0000, $rm16
rm16:
    xorw    %ax, %ax
    movw    %ax, %ds
    movw    %ax, %ss
    movw    $0x7B00, %sp
    movw    rm_regs+30, %ax
    movw    %ax, %es
    movl    rm_regs+4, %ebx
    movl    rm_regs+8, %ecx
    movl    rm_regs+12, %edx
    movl    rm_regs+16, %esi
    movl    rm_regs+20, %edi
    movl    rm_regs+24, %ebp
    movl    rm_regs+0, %eax
    pushw   rm_regs+28
    popw    %ds
    sti
    .byte   0xCD
rm_intno:
    .byte   0
    cli
    pushl   %eax
    pushw   %ds
    xorw    %ax, %ax
    movw    %ax, %ds
    popw    rm_regs+28
    popl    rm_regs+0
    movw    %es, rm_regs+30
    movl    %ebx, rm_regs+4
    movl    %ecx, rm_regs+8
    movl    %edx, rm_regs+12
    movl    %esi, rm_regs+16
    movl    %edi, rm_regs+20
    movl    %ebp, rm_regs+24
    pushfl
    popl    rm_regs+32
    lgdt    gdtr
    movl    %cr0, %eax
    orl     $1, %eax
    movl    %eax, %cr0
    ljmpl   $0x08, $back32

    .code32
back32:
    movw    $0x10, %ax
    movw    %ax, %ds
    movw    %ax, %es
    movw    %ax, %fs
    movw    %ax, %gs
    movw    %ax, %ss
    movl    saved_esp, %esp
    lidt    saved_idt
    movl    caller_regs, %edi
    movl    $rm_regs, %esi
    movl    $9, %ecx
    cld
    rep movsl
    popl    %edi
    popl    %esi
    popl    %ebx
    popl    %ebp
    ret

/* hands over to the kernel: eax = multiboot2 magic, ebx = info, flat segments, paging off, interrupts off */
    .globl vb_jump
vb_jump:
    movl    4(%esp), %ecx
    movl    8(%esp), %ebx
    cli
    movl    $0x36d76289, %eax
    jmp     *%ecx

    .balign 8
gdt:
    .quad   0
    .quad   0x00CF9A000000FFFF          /* 0x08 code32 flat */
    .quad   0x00CF92000000FFFF          /* 0x10 data32 flat */
    .quad   0x00009A000000FFFF          /* 0x18 code16, base 0, 64 KiB */
    .quad   0x000092000000FFFF          /* 0x20 data16 */
gdtr:
    .word   39
    .long   gdt
rm_idtr:
    .word   0x3FF
    .long   0
saved_idt:  .word 0
            .long 0
saved_esp:  .long 0
caller_regs:.long 0
rm_regs:    .skip 36
boot_drive: .byte 0
boot_media: .byte 0
