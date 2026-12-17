/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef _STDLIB_H_
#define _STDLIB_H_
#include <stddef.h>
void *malloc(size_t);
void *calloc(size_t, size_t);
void *realloc(void *, size_t);
void free(void *);
void exit(int) __attribute__((noreturn));
void _Exit(int) __attribute__((noreturn));
void abort(void) __attribute__((noreturn));
int atexit(void (*)(void));
int atoi(const char *);
long atol(const char *);
long strtol(const char *, char **, int);
unsigned long strtoul(const char *, char **, int);
char *getenv(const char *);
int setenv(const char *, const char *, int);
void qsort(void *, size_t, size_t, int (*)(const void *, const void *));
int abs(int);
#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1
#endif
