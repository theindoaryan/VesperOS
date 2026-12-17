/* SPDX-License-Identifier: BSD-3-Clause */
/* process entry: the kernel (or any Linux x86_64 kernel) starts us with rsp -> argc, argv[], NULL, envp[], NULL, auxv[] */
    .text
    .globl _start
    .type _start, @function
_start:
    xorl    %ebp, %ebp
    movq    %rsp, %rdi
    andq    $-16, %rsp
    call    __libc_start
    hlt
    .section .note.GNU-stack,"",@progbits
