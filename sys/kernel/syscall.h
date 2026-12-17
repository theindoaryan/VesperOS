// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_SYSCALL_H
#define VESPEROS_SYSCALL_H
#include "../include/types.h"
#include "uexec.h"

// the system call interface for ring 3 programs: the Linux x86_64 numbers, argument registers and errno values, so a static
// Linux binary (musl, Go, Rust) can run unmodified. Return values: >= 0 success, -errno on failure.
// implemented: read write open openat close lseek fstat ioctl writev access brk mmap(anonymous) munmap mprotect rt_sigaction
// rt_sigprocmask getpid gettid getuid geteuid getgid getegid uname getcwd gettimeofday clock_gettime arch_prctl set_tid_address
// getrandom sched_yield nanosleep exit exit_group.  Everything else returns -ENOSYS (and is remembered in the process for the message).
// not yet: fork, execve, wait4, pipe, dup, signals, threads/futex, file-backed mmap, writing files, directories, sockets.

typedef struct {
    int  (*console_write)(const char *buf, int len);
    int  (*console_read)(char *buf, int max);                    // a line at a time: bytes, 0 = end of input
    int  (*file_open)(const char *path, u64 *handle, u64 *size); // read only. 0 or -errno
    int  (*file_read)(u64 handle, u64 off, void *buf, u32 len);  // bytes or -errno
    u64  (*time_ms)(void);                                       // since boot
    u64  (*wall_s)(void);                                        // seconds since 1970
    const char *(*hostname)(void);
    void (*set_fs)(u64 base);                                    // arch_prctl(ARCH_SET_FS): the thread pointer
} usys_host_t;

long usys_dispatch(uproc_t *p, const usys_host_t *h, u64 num, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, u64 a6);

#define ENOENT 2
#define EIO    5
#define EBADF  9
#define ENOMEM 12
#define EACCES 13
#define EFAULT 14
#define EINVAL 22
#define ENOTTY 25
#define ESPIPE 29
#define ERANGE 34
#define ENOSYS 38
#endif
