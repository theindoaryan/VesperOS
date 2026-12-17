/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef _SYS_SYSINFO_H_
#define _SYS_SYSINFO_H_
struct sysinfo { long uptime; unsigned long loads[3], totalram, freeram, sharedram, bufferram, totalswap, freeswap; unsigned short procs, pad; unsigned long totalhigh, freehigh; unsigned mem_unit; char _f[4]; };
int sysinfo(struct sysinfo *);
#endif
