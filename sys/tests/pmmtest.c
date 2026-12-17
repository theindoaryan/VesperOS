// SPDX-License-Identifier: BSD-3-Clause
// host test of the 16 GiB RAM limit in kernel/pmm.c (the bitmaps for 20 GiB of addresses, but at most 16 GiB of frames)
#include <stdio.h>
#include "../kernel/pmm.h"
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
#define GIB 0x40000000ull
int main(void) {
    // 8 GiB machine: everything above 16 MiB is used
    pmm_range_t m8[] = { { 0, 0xC0000000ull }, { 4 * GIB, 5 * GIB } };           // 3 GiB below the PCI hole + 5 GiB above 4 GiB
    pmm_init(m8, 2);
    CHECK(pmm_total_frames() * 4096 == 0xC0000000ull - 0x1000000ull + 5 * GIB && pmm_ignored_bytes() == 0);
    CHECK(pmm_is_ram(4 * GIB + 0x1000) && !pmm_is_ram(3 * GIB + 0x1000) && !pmm_is_ram(0x2000));   // the PCI hole and the low 16 MiB are not RAM
    // 32 GiB machine: 3 GiB low, 29 GiB from 4 GiB. Exactly 16 GiB is used, the rest is reported as ignored
    pmm_range_t m32[] = { { 0, 0xC0000000ull }, { 4 * GIB, 29 * GIB } };
    pmm_init(m32, 2);
    CHECK(pmm_total_frames() * 4096 == PMM_MAX_BYTES);
    CHECK(pmm_free_frames() == pmm_total_frames());
    CHECK(pmm_ignored_bytes() > 0 && pmm_ignored_bytes() + PMM_MAX_BYTES == (0xC0000000ull - 0x1000000ull) + 29 * GIB);
    // the frames handed out are all inside the mapped addresses and below the 16 GiB worth of frames
    u64 hi = 0; for (int i = 0; i < 1000; i++) { u64 a = pmm_alloc(); CHECK(a >= PMM_BASE && a < PMM_TOP); if (a > hi) hi = a; }
    CHECK(pmm_free_frames() == pmm_total_frames() - 1000);
    // 16 GiB machine, the realistic one: 3 GiB low + 13 GiB high, the top of RAM is at 17 GiB, inside PMM_TOP, everything is used
    pmm_range_t m16[] = { { 0, 0xC0000000ull }, { 4 * GIB, 13 * GIB } };
    pmm_init(m16, 2);
    CHECK(pmm_total_frames() * 4096 == 0xC0000000ull - 0x1000000ull + 13 * GIB && pmm_ignored_bytes() == 0 && pmm_is_ram(17 * GIB - 0x1000));
    // RAM above 20 GiB addresses is never touched
    pmm_range_t hi_ram[] = { { 20 * GIB, 4 * GIB } };
    pmm_init(hi_ram, 1);
    CHECK(pmm_total_frames() == 0 && pmm_ignored_bytes() == 4 * GIB && pmm_alloc() == 0);
    printf("%d checks passed, %d failed\n", checks - fails, fails);
    return fails != 0;
}
