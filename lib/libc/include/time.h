/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef _TIME_H_
#define _TIME_H_
#include <sys/types.h>
struct timespec { long tv_sec; long tv_nsec; };
int nanosleep(const struct timespec *, struct timespec *);
int clock_gettime(int, struct timespec *);
#define CLOCK_REALTIME 0
#define CLOCK_MONOTONIC 1
time_t time(time_t *);
#endif
