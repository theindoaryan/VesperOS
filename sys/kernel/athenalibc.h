// SPDX-License-Identifier: BSD-3-Clause
#ifndef ATHENALIBC_H
#define ATHENALIBC_H
#include "../include/types.h"
#include "string.h"

// small freestanding libc on top of string.h
// k_ prefix avoids gcc treating memcpy/strlen as builtins

void  *k_memmove(void *dst, const void *src, size_t n);
char  *k_strchr(const char *s, int c);
char  *k_strstr(const char *haystack, const char *needle);

// tiny printf: %s %d %u %x %c %% only, no width or precision
// returns the would-be length like snprintf, never overflows buf
int k_snprintf(char *buf, size_t bufsz, const char *fmt, ...);
// same as above but takes a va_list
int k_vsnprintf(char *buf, size_t bufsz, const char *fmt, __builtin_va_list ap);

// posix names, thin wrappers over the k_ versions
// fine to define since the Makefile builds with -fno-builtin
void  *memcpy(void *dst, const void *src, size_t n);
void  *memset(void *dst, int val, size_t n);
void  *memmove(void *dst, const void *src, size_t n);
size_t strlen(const char *s);
int    strcmp(const char *a, const char *b);
int    strncmp(const char *a, const char *b, size_t n);
char  *strcpy(char *dst, const char *src);
char  *strcat(char *dst, const char *src);
char  *strchr(const char *s, int c);
char  *strstr(const char *haystack, const char *needle);

#endif
