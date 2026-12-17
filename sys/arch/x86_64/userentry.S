/* SPDX-License-Identifier: BSD-3-Clause */
/* ring 3: entering a user program, the syscall entry point, and leaving it again.
 * No scheduler yet: user_enter() runs ONE program to completion and returns its exit status to the caller (the shell). */
    .text
    .code64

/* int user_enter(entry in rdi, user_sp in rsi, pml4 in rdx) */
    .globl user_enter
user_enter:
    pushq   %rbx
    pushq   %rbp
    pushq   %r12
    pushq   %r13
    pushq   %r14
    pushq   %r15
    movq    %rsp, saved_krsp(%rip)
    movq    %cr3, %rax
    movq    %rax, saved_kcr3(%rip)
    cli
    movq    %rdx, %cr3                  /* the program's address space: slot 0 (the kernel) is shared, so this code keeps running */
    pushq   $0x23                       /* SS  = user data (0x20) | 3 */
    pushq   %rsi                        /* RSP */
    pushq   $0x2                        /* RFLAGS: only the reserved bit, interrupts off */
    pushq   $0x2B                       /* CS  = user code64 (0x28) | 3 */
    pushq   %rdi                        /* RIP */
    xorl    %eax, %eax
    xorl    %ebx, %ebx
    xorl    %ecx, %ecx
    xorl    %edx, %edx
    xorl    %esi, %esi
    xorl    %edi, %edi
    xorl    %ebp, %ebp
    xorl    %r8d, %r8d
    xorl    %r9d, %r9d
    xorl    %r10d, %r10d
    xorl    %r11d, %r11d
    xorl    %r12d, %r12d
    xorl    %r13d, %r13d
    xorl    %r14d, %r14d
    xorl    %r15d, %r15d
    iretq

/* void user_leave(int status): from the syscall or fault path back to the caller of user_enter. never returns */
    .globl user_leave
user_leave:
    movq    saved_kcr3(%rip), %rax
    movq    %rax, %cr3
    movq    saved_krsp(%rip), %rsp
    movl    %edi, %eax
    popq    %r15
    popq    %r14
    popq    %r13
    popq    %r12
    popq    %rbp
    popq    %rbx
    ret

/* SYSCALL lands here: rax = number, rdi rsi rdx r10 r8 r9 = arguments, rcx = user rip, r11 = user rflags, rsp = still the user's */
    .globl syscall_entry
syscall_entry:
    movq    %rsp, user_rsp_save(%rip)
    leaq    ksys_stack_top(%rip), %rsp
    pushq   user_rsp_save(%rip)
    pushq   %rcx
    pushq   %r11
    pushq   %rbx
    pushq   %rbp
    pushq   %r12
    pushq   %r13
    pushq   %r14
    pushq   %r15
    pushq   %rdi                        /* Linux keeps everything but rax, rcx, r11 across SYSCALL: save the argument registers too */
    pushq   %rsi
    pushq   %rdx
    pushq   %r10
    pushq   %r8
    subq    $8, %rsp                    /* keeps rsp 16-byte aligned at the call */
    pushq   %r9                         /* 7th argument of the C function: a6 (also restored below) */
    movq    %r8, %r9                    /* a5 */
    movq    %r10, %r8                   /* a4 */
    movq    %rdx, %rcx                  /* a3 */
    movq    %rsi, %rdx                  /* a2 */
    movq    %rdi, %rsi                  /* a1 */
    movq    %rax, %rdi                  /* number */
    call    usys_entry_c
    popq    %r9
    addq    $8, %rsp
    popq    %r8
    popq    %r10
    popq    %rdx
    popq    %rsi
    popq    %rdi
    popq    %r15
    popq    %r14
    popq    %r13
    popq    %r12
    popq    %rbp
    popq    %rbx
    popq    %r11
    popq    %rcx
    popq    %rsp                        /* back on the user stack */
    sysretq

    .data
    .balign 8
saved_krsp:     .quad 0
saved_kcr3:     .quad 0
user_rsp_save:  .quad 0

    .bss
    .balign 16
    .globl ksys_stack_bottom, ksys_stack_top
ksys_stack_bottom:
    .skip   32768
ksys_stack_top:

    .section .note.GNU-stack,"",@progbits
