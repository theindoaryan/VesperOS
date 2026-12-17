// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_UEXEC_H
#define VESPEROS_UEXEC_H
#include "../include/types.h"
#include "vm.h"

// running an ELF program in ring 3: build an address space, load the segments, lay out argv/envp/auxv on the stack
// (the System V x86_64 process start, what musl and glibc expect), then jump in. Linux x86_64 ABI: syscalls in kernel/syscall.c.
//
// accepted: static ELF64 x86_64, ET_EXEC linked at 0x80_0000_0000 or above, or ET_DYN (static-pie), which is placed at 0x80_0040_0000.
// not yet: dynamic linking (PT_INTERP), ET_EXEC at the traditional 0x400000 (that range holds the kernel image today: the next step
// is moving the kernel to the upper half), W^X page permissions (every page is user read/write/execute).

#define UE_NOEXEC  (-1)   // not an ELF file at all
#define UE_ARCH    (-2)   // ELF, but not 64-bit x86_64 executable
#define UE_RANGE   (-3)   // a segment outside the user address range (ET_EXEC below 512 GiB)
#define UE_MEM     (-4)   // out of memory
#define UE_BAD     (-5)   // inconsistent headers
#define UE_DYNAMIC (-6)   // needs a dynamic linker (PT_INTERP)

#define UP_FDS 16
typedef struct { int kind; u64 handle, off, size; } ufd_t;     // kind: 0 closed, 1 console, 2 file (read only)

typedef struct {
    vm_space_t space;
    u64 entry, sp;
    u64 brk_start, brk, mmap_next;
    u64 fs_base;
    u64 total_pages;
    bool exited; int status;
    ufd_t fd[UP_FDS];
    u32 uid, gid; int pid;
    u64 rng;
    char unknown_sys[24]; long last_unknown;
} uproc_t;

#define UE_BRK_MAX    (128ull << 20)
#define UE_MMAP_BASE  0x0000010000000000ull               // 1 TiB, grows up
#define UE_MMAP_MAX   (256ull << 20)
#define UE_STACK_TOP  0x00007FFFFFFFF000ull
#define UE_STACK_SIZE (256ull << 10)
#define UE_PIE_BASE   0x0000008000400000ull

// builds the process. argv/envp: NULL-terminated string arrays. 0 or a UE_ code. On failure p->space is already freed
int  uexec_load(uproc_t *p, const u8 *elf, u32 len, const char *const *argv, const char *const *envp, u32 uid, u32 gid, u64 seed);
void uexec_free(uproc_t *p);
const char *uexec_strerror(int e);
bool uexec_supported(void);                                // true on x86_64 builds

// the whole thing from the shell: load, run until exit, free. returns the exit status, 126 cannot execute, 127 not supported here
int  uexec_run(const u8 *elf, u32 len, const char *const *argv, u32 uid, u32 gid);
#endif
