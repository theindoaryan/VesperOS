/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef _FCNTL_H_
#define _FCNTL_H_
#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR 2
#define O_CREAT 0100
#define O_EXCL 0200
#define O_TRUNC 01000
#define O_APPEND 02000
#define O_DIRECTORY 0200000
int open(const char *, int, ...);
#endif
