/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef _SYS_MMAN_H_
#define _SYS_MMAN_H_
#include <stddef.h>
#define PROT_READ 1
#define PROT_WRITE 2
#define PROT_EXEC 4
#define MAP_PRIVATE 2
#define MAP_ANONYMOUS 0x20
#define MAP_FAILED ((void *)-1)
void *mmap(void *, size_t, int, int, int, long);
int munmap(void *, size_t);
#endif
