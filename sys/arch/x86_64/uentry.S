/* SPDX-License-Identifier: BSD-3-Clause */
/* Entry to and exit from ring 3 for the Unix process model.
 *
 * Every process has its own page tables (CR3). They contain the process's pages and, supervisor-only, the first 4 MiB of the kernel's
 * identity map (code, .data, and the .tramp section: IDT, GDT, TSS and the stack below). The kernel itself runs on the boot page
 * tables, which map all RAM and the devices. So entering the kernel means: save the user registers on the one static stack that is
 * mapped in both, load the kernel CR3, copy the frame to the task's own kernel stack and carry on there. Returning is the same in
 * reverse. Interrupts stay off in ring 3 (the kernel polls its devices), so only SYSCALL and the CPU exceptions ever enter.
 *
 * trap_frame_t (arch/x86_64/traps.h) is 22 qwords = 176 bytes, r15 at the lowest address, ss at the highest. */
    .set FRAME_QWORDS, 22
    .set FRAME_SZ, 176

    .section .bss.tramp, "aw", @nobits
    .balign 4096
    .globl uent_stack_bottom, uent_stack_top
uent_stack_bottom:
    .skip 8192
uent_stack_top:
    .globl unix_kcr3, unix_ucr3, unix_ktop, unix_mode, unix_urs
unix_kcr3:  .quad 0                     /* boot page tables: what the kernel runs on */
unix_ucr3:  .quad 0                     /* page tables of the task that returns to ring 3 */
unix_ktop:  .quad 0                     /* top of that task's kernel stack */
unix_urs:   .quad 0                     /* user rsp, parked while the frame is built */
unix_mode:  .quad 0                     /* non-zero once the Unix process model is running */

    .text
/* SYSCALL lands here: CR3 = the task's, rsp = the user stack, rcx = user rip, r11 = user rflags, rax = number */
    .globl unix_syscall_entry
    .type unix_syscall_entry, @function
unix_syscall_entry:
    movq    %rsp, unix_urs(%rip)
    leaq    uent_stack_top(%rip), %rsp
    pushq   $0x23                       /* ss  = user data 0x20 | 3 */
    pushq   unix_urs(%rip)              /* rsp */
    pushq   %r11                        /* rflags */
    pushq   $0x2b                       /* cs  = user code64 0x28 | 3 */
    pushq   %rcx                        /* rip */
    pushq   $0                          /* error */
    pushq   $0x80                       /* vector: the syscall */
    pushq   %rax
    pushq   %rcx
    pushq   %rdx
    pushq   %rbx
    pushq   %rbp
    pushq   %rsi
    pushq   %rdi
    pushq   %r8
    pushq   %r9
    pushq   %r10
    pushq   %r11
    pushq   %r12
    pushq   %r13
    pushq   %r14
    pushq   %r15
    /* falls through: a frame on the static stack, still on the task's CR3 */

/* a frame is on uent_stack (from SYSCALL above or from isr_common for an exception out of ring 3) */
    .globl unix_enter_kernel
    .type unix_enter_kernel, @function
unix_enter_kernel:
    movq    unix_kcr3(%rip), %rax
    movq    %rax, %cr3
    movq    unix_ktop(%rip), %rdx
    subq    $FRAME_SZ, %rdx
    movq    %rsp, %rsi
    movq    %rdx, %rdi
    movl    $FRAME_QWORDS, %ecx
    cld
    rep movsq
    movq    %rdx, %rsp
    movq    %rdx, %rdi
    xorl    %ebp, %ebp
    call    unix_trap                   /* void unix_trap(trap_frame_t *): may switch tasks, returns when this one runs again */

/* rsp -> trap_frame_t on the task's kernel stack: go back to ring 3 */
    .globl unix_return
    .type unix_return, @function
unix_return:
    cli
    leaq    uent_stack_top(%rip), %rdi
    subq    $FRAME_SZ, %rdi
    movq    %rdi, %rdx
    movq    %rsp, %rsi
    movl    $FRAME_QWORDS, %ecx
    cld
    rep movsq
    movq    %rdx, %rsp
    movq    unix_ucr3(%rip), %rax
    movq    %rax, %cr3
    popq    %r15
    popq    %r14
    popq    %r13
    popq    %r12
    popq    %r11
    popq    %r10
    popq    %r9
    popq    %r8
    popq    %rdi
    popq    %rsi
    popq    %rbp
    popq    %rbx
    popq    %rdx
    popq    %rcx
    popq    %rax
    addq    $16, %rsp                   /* vector, error */
    iretq

/* void unix_switch_to(u64 *save_old_ksp, u64 new_ksp): kernel stack switch between tasks (callee-saved registers only) */
    .globl unix_switch_to
    .type unix_switch_to, @function
unix_switch_to:
    pushq   %rbp
    pushq   %rbx
    pushq   %r12
    pushq   %r13
    pushq   %r14
    pushq   %r15
    movq    %rsp, (%rdi)
    movq    %rsi, %rsp
    popq    %r15
    popq    %r14
    popq    %r13
    popq    %r12
    popq    %rbx
    popq    %rbp
    ret

/* a new task's first run: switch_to's ret lands here with rsp -> its trap frame */
    .globl unix_task_first
    .type unix_task_first, @function
unix_task_first:
    jmp     unix_return

    .section .note.GNU-stack,"",@progbits
