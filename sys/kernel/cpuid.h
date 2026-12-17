// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_CPUID_H
#define VESPEROS_CPUID_H
#include "../include/types.h"

// fills a 13-byte buffer (12 chars + NUL) with the CPU vendor string
void cpuid_vendor(char out[13]);
// fills a 49-byte buffer with the brand string if the CPU supports it
void cpuid_brand(char out[49]);

// 1 if the cpu can run the x86_64 kernel (CPUID 0x80000001 EDX bit 29), 0 on 32-bit-only cpus
int cpuid_has_long_mode(void);

#endif
