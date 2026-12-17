// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_PMM_H
#define VESPEROS_PMM_H
#include "../include/types.h"

// physical memory manager: 4 KiB frames from 16 MiB up, one bit each, at most PMM_MAX_BYTES of them (16 GiB). The addresses
// it knows end at PMM_TOP (20 GiB, the identity-mapped part of memory): a 16 GiB machine has RAM up to about 17 GiB because of the PCI hole.
// More RAM than the limit is simply left unused. It does not matter which DDR generation the memory is: the kernel sees addresses.
// Below 16 MiB stay the kernel image, the boot loader's leftovers and legacy memory: nothing there is ever handed out.

#define PMM_PAGE  4096ull
#define PMM_BASE  0x1000000ull
#define PMM_TOP   0x500000000ull               /* 20 GiB */
#define PMM_MAX_BYTES 0x400000000ull           /* 16 GiB of frames at most */

typedef struct { u64 base, len; } pmm_range_t;

void pmm_init(const pmm_range_t *usable, int n);     // the usable RAM regions, clipped to [PMM_BASE, PMM_TOP). Replaces any earlier state
u64  pmm_alloc(void);                                // physical address of a free frame, 0 when none is left (the frame is not cleared)
void pmm_free(u64 pa);                               // frees a frame; a bad or double free is ignored (and counted)
u64  pmm_free_frames(void);
u64  pmm_total_frames(void);
u64  pmm_bad_frees(void);
bool pmm_is_ram(u64 pa);                             // the frame at pa (any address) belongs to the manager (usable RAM), whether free or not
u64  pmm_ignored_bytes(void);                        // usable RAM seen at init but left unused because of the 16 GiB limit or PMM_TOP
#endif
