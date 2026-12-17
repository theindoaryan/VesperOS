// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_MMIO_H
#define VESPEROS_MMIO_H
#include "types.h"

// pointer to access the phys range [phys, phys+len) of device memory (pci bar, framebuffer)
// below 4 GiB: identity-mapped, returned as is
// above 4 GiB: x86_64 only, adds an uncached mapping
// NULL if unreachable, always check (i686 + bar above 4 GiB)
volatile void *mmio_map(u64 phys, u64 len);

// combines a bar (+ upper half if 64-bit) into a physical address, 0 for io/unassigned bars
// *is64 says whether it was 64-bit
static inline u64 mmio_bar_base(u32 lo, u32 hi, int *is64) {
    if (lo & 1) { if (is64) *is64 = 0; return 0; }
    int wide = ((lo >> 1) & 3) == 2;
    if (is64) *is64 = wide;
    u64 base = (u64)(lo & ~0xFu);
    if (wide) base |= (u64)hi << 32;
    return base;
}
#endif
