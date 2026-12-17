// SPDX-License-Identifier: BSD-3-Clause
// 64-bit only: paging and 64-bit arithmetic, and the 32-bit kernel has no libgcc for the latter
#if defined(__x86_64__)
#include "pmm.h"
#include "string.h"

#define NFRAMES ((PMM_TOP - PMM_BASE) / PMM_PAGE)
static u32 used[NFRAMES / 32 + 1];      // 1 = in use or not RAM
static u32 isram[NFRAMES / 32 + 1];     // 1 = a frame the manager owns
static u64 nfree, ntotal, hint, badfree, ignored;

static void set(u64 f)   { used[f >> 5] |= 1u << (f & 31); }
static void clear(u64 f) { used[f >> 5] &= ~(1u << (f & 31)); }
static bool get(u64 f)   { return (used[f >> 5] >> (f & 31)) & 1; }

void pmm_init(const pmm_range_t *r, int n) {
    k_memset(used, 0xFF, sizeof used); k_memset(isram, 0, sizeof isram);     // everything is "not RAM" until a region says otherwise
    nfree = ntotal = hint = badfree = ignored = 0;
    for (int i = 0; i < n; i++) {
        u64 a = r[i].base, b = r[i].base + r[i].len;
        if (b < a) continue;
        a = (a + PMM_PAGE - 1) & ~(PMM_PAGE - 1); b &= ~(PMM_PAGE - 1);
        if (a < PMM_BASE) a = PMM_BASE;
        if (b > a && b > PMM_TOP) { ignored += b - (a > PMM_TOP ? a : PMM_TOP); b = PMM_TOP; }       // above the addresses we map
        for (u64 pa = a; pa < b; pa += PMM_PAGE) {
            u64 f = (pa - PMM_BASE) / PMM_PAGE;
            if ((isram[f >> 5] >> (f & 31)) & 1) continue;
            if (ntotal * PMM_PAGE >= PMM_MAX_BYTES) { ignored += PMM_PAGE; continue; }                // the 16 GiB limit: the rest of the RAM stays unused
            isram[f >> 5] |= 1u << (f & 31); clear(f); nfree++; ntotal++;
        }
    }
}

u64 pmm_alloc(void) {
    if (!nfree) return 0;
    for (u64 k = 0; k < NFRAMES; k++) {
        u64 f = (hint + k) % NFRAMES;
        if (f % 32 == 0 && used[f >> 5] == 0xFFFFFFFFu) { k += 31; continue; }     // a full word: skip it whole
        if (!get(f)) { set(f); nfree--; hint = f + 1; return PMM_BASE + f * PMM_PAGE; }
    }
    return 0;
}

void pmm_free(u64 pa) {
    if (pa < PMM_BASE || pa >= PMM_TOP || (pa & (PMM_PAGE - 1))) { badfree++; return; }
    u64 f = (pa - PMM_BASE) / PMM_PAGE;
    if (!((isram[f >> 5] >> (f & 31)) & 1) || !get(f)) { badfree++; return; }        // not ours, or already free
    clear(f); nfree++;
    if (f < hint) hint = f;
}

u64 pmm_free_frames(void) { return nfree; }
u64 pmm_total_frames(void) { return ntotal; }
u64 pmm_bad_frees(void) { return badfree; }
u64 pmm_ignored_bytes(void) { return ignored; }
bool pmm_is_ram(u64 pa) {
    if (pa < PMM_BASE || pa >= PMM_TOP) return false;
    u64 f = (pa - PMM_BASE) / PMM_PAGE;
    return (isram[f >> 5] >> (f & 31)) & 1;
}

#endif   // __x86_64__
