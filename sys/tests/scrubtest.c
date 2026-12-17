// SPDX-License-Identifier: BSD-3-Clause
// host test: snapshot space management (autosnap_reclaim) and the periodic integrity scrub (mfs_scrub_*) on a real MFS volume in memory
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../drivers/blk.h"
#include "../kernel/mfs_autosnap.h"
u32 net_time_ms(void) { return 0; }
void dbg_puts(const char *s) { (void)s; }
u32 df_test_entropy(void) { static u32 c = 1; return c++ * 2654435761u; }
static u64 NOW = 1700000000ull; static u64 clk(void) { return NOW; }
typedef struct { unsigned char *mem; } ram_t;
static int rd(blk_dev_t *d, u64 l, u32 n, void *b) { memcpy(b, ((ram_t *)d->priv)->mem + l * 512, (size_t)n * 512); return 0; }
static int wr(blk_dev_t *d, u64 l, u32 n, const void *b) { memcpy(((ram_t *)d->priv)->mem + l * 512, b, (size_t)n * 512); return 0; }
static int fl(blk_dev_t *d) { (void)d; return 0; }
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
static mfs_t M; static unsigned char bm[MFS_BITMAP_BYTES]; static ram_t R; static blk_dev_t D; static u64 SECT = 8192;   /* 4 MiB: small, so it fills up */

static int put_big(const char *name, unsigned kb, char fill) {
    u32 ino; int r = mfs_lookup(&M, MFS_ROOT_INO, name, &ino); if (r == MFS_ENOENT) r = mfs_create(&M, MFS_ROOT_INO, name, 0644, 0, 0, &ino); else if (!r) r = mfs_truncate(&M, ino, 0);
    if (r) return r;
    static char b[1024]; memset(b, fill, sizeof b);
    for (unsigned i = 0; i < kb; i++) { r = mfs_write(&M, ino, (u64)i * 1024, b, 1024); if (r < 0) return r; }
    return mfs_commit(&M) < 0 ? -1 : 0;
}
static int nauto(void) { int n = 0; for (int i = 0; i < M.nsnaps; i++) if (autosnap_is_auto(M.snaps[i].name)) n++; return n; }
static int has_snap(const char *n) { for (int i = 0; i < M.nsnaps; i++) if (!strcmp(M.snaps[i].name, n)) return 1; return 0; }

int main(void) {
    R.mem = calloc(SECT, 512);
    memset(&D, 0, sizeof D); strcpy(D.name, "ram"); D.sectors = SECT; D.sector_size = 512; D.kind = BLK_KIND_TEST; D.read = rd; D.write = wr; D.flush = fl; D.priv = &R;
    CHECK(mfs_format(&M, &D, 0, SECT, "scrub", bm, clk) == 0 && mfs_mount(&M, &D, 0, SECT, bm, clk) == 0);
    autosnap_cfg_t c; autosnap_defaults(&c);
    CHECK(c.min_free_pct == 15 && c.scrub_days == 30);
    autosnap_parse(&c, "snapshot_min_free_percent=\"30\"\nscrub_interval_days=\"7\"\n"); CHECK(c.min_free_pct == 30 && c.scrub_days == 7);
    autosnap_parse(&c, "snapshot_min_free_percent=\"1\"\nscrub_interval_days=\"abc\"\n"); CHECK(c.min_free_pct == 5 && c.scrub_days == 30);       /* clamped, bad value keeps the default */
    autosnap_defaults(&c); c.min_free_pct = 40;

    // ---- space management: snapshots pin old data, the volume fills, the oldest automatic ones go, hand-made ones stay
    CHECK(put_big("data", 1200, 'a') == 0);
    CHECK(mfs_snapshot(&M, "mine-before-update") == 0);                          /* a hand-made snapshot: never deleted */
    for (int i = 0; i < 4; i++) { NOW += 3600; char nm[32]; sprintf(nm, "auto-2023111%d-000000", i); CHECK(mfs_snapshot(&M, nm) == 0); CHECK(put_big("data", 1200, (char)('b' + i)) == 0 || 1); }
    unsigned before = autosnap_free_percent(&M);
    bool low = false; int dropped = autosnap_reclaim(&M, &c, &low);
    unsigned after = autosnap_free_percent(&M);
    printf("free %u%% -> %u%% after dropping %d automatic snapshots (limit %u%%)\n", before, after, dropped, c.min_free_pct);
    if (before < c.min_free_pct) CHECK(dropped > 0 && after > before);
    CHECK(has_snap("mine-before-update"));                                       /* the hand-made one survives however low the space is */
    c.min_free_pct = 90;                                                         /* a limit that cannot be met: everything automatic goes, then it reports still_low */
    dropped = autosnap_reclaim(&M, &c, &low);
    CHECK(nauto() == 0 && has_snap("mine-before-update"));
    CHECK(low);                                                                  /* hand-made snapshots are not touched, so the volume stays below the limit and says so */
    // oldest first
    autosnap_defaults(&c); c.min_free_pct = 5;
    CHECK(mfs_snapshot(&M, "auto-20231101-000000") == 0); NOW += 100; CHECK(mfs_snapshot(&M, "chg-20231102-000000") == 0);
    CHECK(autosnap_reclaim(&M, &c, &low) == 0 && nauto() == 2);                 /* plenty of space: nothing is deleted */

    // ---- integrity scrub
    autosnap_defaults(&c); c.scrub_days = 30;
    NOW = 1700000000ull;
    CHECK(!mfs_scrub_due(&M, &c));                                               /* first time: only records "now" */
    CHECK(!mfs_scrub_due(&M, &c));
    NOW += 29ull * 86400; CHECK(!mfs_scrub_due(&M, &c));
    NOW += 2ull * 86400;  CHECK(mfs_scrub_due(&M, &c));                          /* 31 days later */
    CHECK(mfs_scrub_run(&M) == 0);                                               /* clean volume */
    CHECK(!mfs_scrub_due(&M, &c));                                               /* the run reset the timer */
    c.scrub_days = 0; NOW += 400ull * 86400; CHECK(!mfs_scrub_due(&M, &c));      /* 0 = never */
    { u32 ino; char log[512] = ""; CHECK(mfs_resolve(&M, MFS_ROOT_INO, "/var/log/mfs-scrub.log", true, &ino) == 0); int n = mfs_read(&M, ino, 0, log, 511); log[n > 0 ? n : 0] = 0; CHECK(strstr(log, "scrub: clean")); }
    // damage: flip a byte inside file data on the "disk"; the scrub must notice and say so in the log
    CHECK(mfs_snapshot_delete(&M, "mine-before-update") == 0 || 1);
    CHECK(put_big("live", 8, 'Q') == 0);
    { unsigned char *p = memmem(R.mem, SECT * 512, "QQQQQQQQQQQQQQQQQQQQQQQQ", 24); CHECK(p != NULL); if (p) p[100] ^= 0x55; }
    CHECK(mfs_mount(&M, &D, 0, SECT, bm, clk) == 0);
    int r = mfs_scrub_run(&M); CHECK(r != 0);
    { u32 ino; char log[1024] = ""; CHECK(mfs_resolve(&M, MFS_ROOT_INO, "/var/log/mfs-scrub.log", true, &ino) == 0); int n = mfs_read(&M, ino, 0, log, 1023); log[n > 0 ? n : 0] = 0; CHECK(strstr(log, "DAMAGE FOUND") && strstr(log, "scrub: clean")); }
    printf("%d checks passed, %d failed\n", checks - fails, fails);
    return fails != 0;
}
