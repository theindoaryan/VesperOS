/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef _DIRENT_H_
#define _DIRENT_H_
#define DT_DIR 4
#define DT_REG 8
struct dirent { unsigned long d_ino; long d_off; unsigned short d_reclen; unsigned char d_type; char d_name[256]; };
typedef struct __DIR DIR;
DIR *opendir(const char *);
struct dirent *readdir(DIR *);
int closedir(DIR *);
#endif
