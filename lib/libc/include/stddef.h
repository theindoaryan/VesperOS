/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef _STDDEF_H_
#define _STDDEF_H_
typedef unsigned long size_t;
typedef long ssize_t;
typedef long ptrdiff_t;
typedef int wchar_t;
#define NULL ((void *)0)
#define offsetof(t, m) __builtin_offsetof(t, m)
#endif
