// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_DMA_H
#define VESPEROS_DMA_H
#include "types.h"

// bus (dma) addresses of kernel objects, identity-mapped so it's the pointer value
// descriptors take 64-bit addresses as two 32-bit halves (high is 0 on i686)
// never write (u32)ptr, it truncates on x86_64
static inline u64 dma_addr(const void *p) { return (u64)(uptr)p; }
static inline u32 dma_lo(const void *p)   { return (u32)((u64)(uptr)p & 0xFFFFFFFFu); }
static inline u32 dma_hi(const void *p)   { return (u32)((u64)(uptr)p >> 32); }

// compiler barrier for "device just wrote this memory", stops loads hoisting above the ready check
static inline void dma_rmb(void) { __asm__ volatile ("" ::: "memory"); }

// for 32-bit-only hardware (uhci frame lists, legacy virtio pfns)
// static kernel buffers sit above 1 MiB so this holds, the check turns a violation into a clean failure
// returns 0 and sets *out, -1 if it doesn't fit
static inline int dma_lo32_checked(const void *p, u32 *out) {
    u64 a = (u64)(uptr)p;
    if (a >> 32) return -1;
    *out = (u32)a;
    return 0;
}
#endif
