/* SPDX-License-Identifier: BSD-3-Clause */
/* long __syscall(long n, long a1, long a2, long a3, long a4, long a5, long a6): the Linux x86_64 syscall ABI */
    .text
    .globl __syscall
    .type __syscall, @function
__syscall:
    movq    %rdi, %rax
    movq    %rsi, %rdi
    movq    %rdx, %rsi
    movq    %rcx, %rdx
    movq    %r8, %r10
    movq    %r9, %r8
    movq    8(%rsp), %r9
    syscall
    ret
    .section .note.GNU-stack,"",@progbits
