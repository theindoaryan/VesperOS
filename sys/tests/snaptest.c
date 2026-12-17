// SPDX-License-Identifier: BSD-3-Clause
// host test for the automatic MFS snapshots (kernel/mfs_autosnap.c) on a real MFS volume with a controllable clock:
// MFS.conf is created by the skeleton, parsed, the 2-day timer, the change gap, updates, rotation, hand-made snapshots survive
// build and run: make test-snap
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../drivers/blk.h"
#include "../kernel/mfsfs.h"
#include "../kernel/mfs_autosnap.h"
#include "../kernel/rc_template.h"

u32 net_time_ms(void) { return 0; }
void dbg_puts(const char *s) { (void)s; }
u32 df_test_entropy(void) { static u32 c = 1; return c++ * 2654435761u; }

static int n_pass, n_fail;
static void check(int ok, const char *w, int line) { if (ok) n_pass++; else { n_fail++; printf("  FAIL (line %d): %s\n", line, w); } }
#define CHECK(c) check((c), #c, __LINE__)

static u8 *mem;
static int rr(blk_dev_t *d, u64 l, u32 n, void *b) { (void)d; memcpy(b, mem + l * 512, (size_t)n * 512); return 0; }
static int rw(blk_dev_t *d, u64 l, u32 n, const void *b) { (void)d; memcpy(mem + l * 512, b, (size_t)n * 512); return 0; }
static u64 NOW;                                           // the test's clock
static u64 clk(void) { return NOW; }
static mfs_t V; static u8 bm[MFS_BITMAP_BYTES];

#define DAY 86400ull
static const u64 T0 = 1793000000ull;                      // 2026-10-26

static int count_prefix(const char *p) { int n = 0; for (int i = 0; i < mfs_snapshot_count(&V); i++) if (!strncmp(mfs_snapshot_at(&V, i)->name, p, strlen(p))) n++; return n; }
static void touch(const char *name) { u32 ino; mfs_create(&V, MFS_ROOT_INO, name, 0644, 0, 0, &ino); mfs_commit(&V); }

int main(void) {
    mem = calloc(32768, 512);
    blk_dev_t d; memset(&d, 0, sizeof d); strcpy(d.name, "ram"); d.sectors = 32768; d.sector_size = 512; d.read = rr; d.write = rw;
    NOW = T0;
    CHECK(mfs_format(&V, &d, 0, d.sectors, "snap", bm, clk) == 0 && mfs_make_skeleton_host(&V, "snapbox") == 0);

    printf("[MFS.conf in /boot/vesperkrnl]\n");
    u32 ino; char txt[2048];
    CHECK(mfs_resolve(&V, MFS_ROOT_INO, "/boot/vesperkrnl/MFS.conf", true, &ino) == 0);
    int n = mfs_read(&V, ino, 0, txt, sizeof txt - 1); txt[n > 0 ? n : 0] = 0;
    CHECK(n > 100 && strstr(txt, "snapshot_interval_days=\"2\""));
    CHECK(mfs_resolve(&V, MFS_ROOT_INO, "/etc/agni/rc.conf", true, &ino) == 0);
    n = mfs_read(&V, ino, 0, txt, sizeof txt - 1); txt[n > 0 ? n : 0] = 0;
    CHECK(strstr(txt, "\nhostname=\"snapbox\"\n") && strstr(txt, "\nhespernetd_enable_init=\"TRUE\"") && !strstr(txt, "\n#hostname"));   // the host name from the installer, settings active

    autosnap_cfg_t c;
    CHECK(autosnap_load(&V, &c) == 0 && c.enabled && c.interval_days == 2 && c.on_change && c.on_update && c.change_gap_min == 10 && c.keep_timer == 8 && c.keep_change == 8);
    autosnap_parse(&c, "snapshots_enable=\"no\"\nsnapshot_interval_days=\"7\"\nsnapshot_keep_timer=\"99\"\nsnapshot_keep_change=\"abc\"\nsnapshot_change_gap_minutes=\"0\"\n");
    CHECK(!c.enabled && c.interval_days == 7 && c.keep_timer == 12 && c.keep_change == 8 && c.change_gap_min == 0);   // clamped, garbage keeps the default
    autosnap_defaults(&c);

    printf("[every 2 days]\n");
    char nm[32];
    CHECK(autosnap_check(&V, &c, SNAP_TIMER, nm) == 1);                       // first boot: baseline snapshot
    CHECK(!strcmp(nm, "auto-20261026-203320") || !strncmp(nm, "auto-2026", 9));
    CHECK(count_prefix("auto-") == 1);
    NOW = T0 + 1 * DAY + 82800; CHECK(autosnap_check(&V, &c, SNAP_TIMER, NULL) == 0);      // 1 day 23 h: not yet
    NOW = T0 + 2 * DAY;        CHECK(autosnap_check(&V, &c, SNAP_TIMER, NULL) == 1);       // 2 days: due
    CHECK(count_prefix("auto-") == 2);
    CHECK(autosnap_next_due(&V, &c) == T0 + 4 * DAY);
    char tm[20]; autosnap_fmt_time(1793000000ull, tm); CHECK(!strcmp(tm, "2026-10-26 07:33:20"));
    autosnap_fmt_time(951782400ull + 0, tm); CHECK(!strcmp(tm, "2000-02-29 00:00:00"));      // leap day

    printf("[after changes: at most one per gap]\n");
    NOW = T0 + 2 * DAY + 60; touch("a");  CHECK(autosnap_check(&V, &c, SNAP_CHANGE, NULL) == 0);   // 1 minute after a timed snapshot: inside the gap
    NOW += 11 * 60;           touch("b");  CHECK(autosnap_check(&V, &c, SNAP_CHANGE, nm) == 1 && !strncmp(nm, "chg-", 4));
    NOW += 60;                touch("c");  CHECK(autosnap_check(&V, &c, SNAP_CHANGE, NULL) == 0);
    c.on_change = false; NOW += 3600; CHECK(autosnap_check(&V, &c, SNAP_CHANGE, NULL) == 0); c.on_change = true;

    printf("[after updates: always]\n");
    NOW += 1; CHECK(autosnap_check(&V, &c, SNAP_UPDATE, nm) == 1 && !strncmp(nm, "upd-", 4));
    NOW += 1; CHECK(autosnap_check(&V, &c, SNAP_UPDATE, NULL) == 1);
    c.on_update = false; NOW += 1; CHECK(autosnap_check(&V, &c, SNAP_UPDATE, NULL) == 0); c.on_update = true;

    printf("[master switch, unset clock]\n");
    c.enabled = false; NOW += 30 * DAY; CHECK(autosnap_check(&V, &c, SNAP_TIMER, NULL) == 0); c.enabled = true;
    u64 keep_now = NOW; NOW = 5; CHECK(autosnap_check(&V, &c, SNAP_UPDATE, NULL) == 0); NOW = keep_now;   // RTC reads 1970: no names, no snapshots

    printf("[rotation and hand-made snapshots]\n");
    CHECK(mfs_snapshot(&V, "mine-before-experiment") == 0 && mfs_snapshot(&V, "keepme") == 0);
    for (int i = 0; i < 40; i++) { NOW += 4 * DAY; CHECK(autosnap_check(&V, &c, SNAP_TIMER, NULL) == 1); }
    CHECK(count_prefix("auto-") == 8);                                          // keep_timer
    for (int i = 0; i < 40; i++) { NOW += 1; CHECK(autosnap_check(&V, &c, SNAP_UPDATE, NULL) == 1); }
    CHECK(count_prefix("upd-") + count_prefix("chg-") == 8);                    // keep_change
    CHECK(count_prefix("mine-before-experiment") == 1 && count_prefix("keepme") == 1);   // never rotated out
    CHECK(mfs_snapshot_count(&V) <= MFS_MAX_SNAPS);
    CHECK(autosnap_is_auto("auto-x") && autosnap_is_auto("chg-x") && autosnap_is_auto("upd-x") && !autosnap_is_auto("vpkg-auto-3") && !autosnap_is_auto("mine"));

    printf("[a full table of hand-made snapshots]\n");
    for (int i = mfs_snapshot_count(&V); i < MFS_MAX_SNAPS; i++) { char b[32]; snprintf(b, sizeof b, "m%d", i); CHECK(mfs_snapshot(&V, b) == 0); }
    NOW += 1; CHECK(autosnap_check(&V, &c, SNAP_UPDATE, NULL) == 1);           // makes room by rotating an automatic one out
    CHECK(mfs_snapshot_count(&V) <= MFS_MAX_SNAPS && count_prefix("keepme") == 1);

    printf("[rollback goes back to a snapshot]\n");
    touch("after-snapshot");
    CHECK(mfs_resolve(&V, MFS_ROOT_INO, "/after-snapshot", true, &ino) == 0);
    CHECK(mfs_snapshot_rollback(&V, "keepme") == 0 && mfs_resolve(&V, MFS_ROOT_INO, "/after-snapshot", true, &ino) != 0);
    CHECK(mfs_check(&V) == 0);

    printf("\n%d checks passed, %d failed\n", n_pass, n_fail);
    free(mem);
    return n_fail ? 1 : 0;
}
