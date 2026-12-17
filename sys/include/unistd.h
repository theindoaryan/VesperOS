// SPDX-License-Identifier: BSD-3-Clause
#ifndef ATHENA_UNISTD_H
#define ATHENA_UNISTD_H
#include "types.h"

typedef __PTRDIFF_TYPE__ ssize_t;   // pointer-width: s32 on i686, s64 on x86_64
typedef __PTRDIFF_TYPE__ off_t;

#define O_RDONLY 0x0000
#define O_WRONLY 0x0001
#define O_RDWR   0x0002
#define O_CREAT  0x0040
#define O_TRUNC  0x0200
#define O_APPEND 0x0400

#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2

#define STDIN_FILENO  0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2

int     open(const char *path, int flags);
ssize_t read(int fd, void *buf, size_t count);
ssize_t write(int fd, const void *buf, size_t count);
int     close(int fd);
off_t   lseek(int fd, off_t offset, int whence);

#endif
