// SPDX-License-Identifier: BSD-3-Clause
// identity-maps device memory above 4 GiB on demand (64-bit BARs, high framebuffers)
// below 4 GiB is already mapped by boot_tables.S and returned untouched. The boot tables also map 4..BOOT_GIB GiB as ordinary
// (cached) memory so RAM above 4 GiB is usable; a device in that range is re-mapped uncached here, unless the page is RAM.
// 2 MiB pages, uncached (PWT|PCD): fine for registers, slow for a framebuffer
// single cpu, interrupts off, no locking
#include "../../include/mmio.h"
#include "../../kernel/debug.h"

#ifndef BOOT_GIB
#define BOOT_GIB 20                        // GiB identity-mapped by boot_tables.S (tools/gen_boot_tables.py)
#endif
int (*mmio_is_ram)(u64 phys);              // set by the kernel: 1 if the 2 MiB page at phys is RAM the memory manager owns

#ifndef HOST_TEST
extern u64 boot_pdpt[512];        // defined in boot_tables.S
#else
extern u64 boot_pdpt[512];        // defined by tests/archtest.c
#endif

#define MMIO_PD_POOL 8                     // each page directory covers 1 GiB, 8 = up to 8 distinct GiB above the boot map
#ifdef HOST_TEST
u64 pd_pool[MMIO_PD_POOL][512] __attribute__((aligned(4096)));   // visible to the test
int pd_used = 0;
#else
static u64 pd_pool[MMIO_PD_POOL][512] __attribute__((aligned(4096)));
static int pd_used = 0;
#endif

volatile void *mmio_map(u64 phys, u64 len) {
    if (len == 0) len = 1;
    u64 end = phys + len;
    if (end < phys) return NULL;                         // wrapped
    if (end <= (1ULL << 32)) return (volatile void *)(uptr)phys;   // already identity-mapped
    if (end > (1ULL << 39)) return NULL;                 // beyond what one PDPT (512 GiB) covers

    for (u64 page = phys >> 21; page <= ((end - 1) >> 21); page++) {
        u64 gib = page >> 9;
        if (gib < 4) continue;                           // part of the range is below 4 GiB: boot map has it
        u64 *pd;
        if (!(boot_pdpt[gib] & 1)) {
            if (pd_used >= MMIO_PD_POOL) { dbg_puts("[mmio] page-directory pool exhausted\n"); return NULL; }
            pd = pd_pool[pd_used++];                     // zero-filled (.bss)
            boot_pdpt[gib] = (u64)(uptr)pd | 0x03;       // present | writable
        } else {
            pd = (u64 *)(uptr)(boot_pdpt[gib] & ~0xFFFULL);
        }
        u64 idx = page & 511;
        if (!(pd[idx] & 1))
            pd[idx] = (page << 21) | 0x9B;               // present | writable | PWT | PCD | 2 MiB page
        else if (gib < BOOT_GIB && (pd[idx] & 0x80) && !(pd[idx] & 0x10) && !(mmio_is_ram && mmio_is_ram(page << 21)))
            pd[idx] |= 0x18;                             // boot-mapped as RAM but it is a device: make it uncached (PWT | PCD)
    }
#ifndef HOST_TEST
    u64 cr3;                                             // flush: new translations must be seen
    __asm__ volatile ("mov %%cr3, %0\n\tmov %0, %%cr3" : "=r"(cr3) :: "memory");
#endif

    dbg_puts("[mmio] mapped phys "); dbg_hex(phys, 12); dbg_puts(" len "); dbg_hex(len, 8); dbg_puts(" (uncached)\n");
    return (volatile void *)(uptr)phys;
}
