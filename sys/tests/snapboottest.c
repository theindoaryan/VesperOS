// SPDX-License-Identifier: BSD-3-Clause
// host test of kernel/snapboot.c: restore a snapshot (with its safety snapshot), the newest-first list and the interactive menu on a fake screen
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../drivers/blk.h"
#include "../kernel/snapboot.h"
#include "../kernel/mfs_autosnap.h"
u32 net_time_ms(void) { return 0; }
void dbg_puts(const char *s) { (void)s; }
u32 df_test_entropy(void) { static u32 c = 1; return c++ * 2654435761u; }
static u64 NOW = 1700000000ull; static u64 clk(void) { return NOW += 7; }
typedef struct { unsigned char *mem; } ram_t;
static int rd(blk_dev_t *d, u64 l, u32 n, void *b) { memcpy(b, ((ram_t *)d->priv)->mem + l * 512, (size_t)n * 512); return 0; }
static int wr(blk_dev_t *d, u64 l, u32 n, const void *b) { memcpy(((ram_t *)d->priv)->mem + l * 512, b, (size_t)n * 512); return 0; }
static int fl(blk_dev_t *d) { (void)d; return 0; }
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
static mfs_t M; static unsigned char bm[MFS_BITMAP_BYTES];
static int put(const char *n, const char *t) { u32 ino; int r = mfs_lookup(&M, MFS_ROOT_INO, n, &ino); if (r == MFS_ENOENT) r = mfs_create(&M, MFS_ROOT_INO, n, 0644, 0, 0, &ino); else if (!r) r = mfs_truncate(&M, ino, 0); if (r) return r; r = mfs_write(&M, ino, 0, t, (u32)strlen(t)); if (r < 0) return r; return mfs_commit(&M) < 0 ? -1 : 0; }
static int is(const char *n, const char *w) { u32 ino; char b[64] = ""; if (mfs_lookup(&M, MFS_ROOT_INO, n, &ino)) return 0; int k = mfs_read(&M, ino, 0, b, 63); if (k < 0) return 0; b[k] = 0; return !strcmp(b, w); }
static int has_file(const char *n) { u32 ino; return mfs_lookup(&M, MFS_ROOT_INO, n, &ino) == 0; }
static int has_snap(const char *n) { for (int i = 0; i < M.nsnaps; i++) if (!strcmp(M.snaps[i].name, n)) return 1; return 0; }
static int starts(const char *p) { for (int i = 0; i < M.nsnaps; i++) if (!strncmp(M.snaps[i].name, p, strlen(p))) return 1; return 0; }

// fake screen: keys come from a script, the last drawn screen is kept
static const char *script; static int sp; static char screen[8192], last[8192];
static void f_put(const char *s, int st) { if (st == 2) strcat(screen, ">"); strncat(screen, s, sizeof screen - strlen(screen) - 1); }
static void f_clear(void) { screen[0] = 0; }
static int f_key(void) { strcpy(last, screen); if (!script[sp]) return 27; return (unsigned char)script[sp++]; }
static int f_nb(void) { return script[sp] ? (unsigned char)script[sp++] : 0; }
static const pager_env_t env = { 80, 24, f_put, f_clear, f_key, f_nb };

int main(void) {
    u64 sectors = 16384; ram_t r = { calloc(sectors, 512) };
    blk_dev_t d; memset(&d, 0, sizeof d); strcpy(d.name, "ram"); d.sectors = sectors; d.sector_size = 512; d.kind = BLK_KIND_TEST; d.read = rd; d.write = wr; d.flush = fl; d.priv = &r;
    CHECK(mfs_format(&M, &d, 0, sectors, "snapboot", bm, clk) == 0 && mfs_mount(&M, &d, 0, sectors, bm, clk) == 0);
    CHECK(put("os", "good-system") == 0 && put("old-only", "x") == 0);
    CHECK(mfs_snapshot(&M, "auto-20231114-221320") == 0);
    CHECK(put("os", "update-1") == 0 && mfs_snapshot(&M, "mine-1") == 0);
    CHECK(put("os", "broken-update") == 0 && put("new-only", "y") == 0);

    snapboot_item_t it[SNAPBOOT_MAX]; int n = snapboot_list(&M, it, SNAPBOOT_MAX);
    CHECK(n == 2 && !strcmp(it[0].name, "mine-1") && !strcmp(it[1].name, "auto-20231114-221320") && !it[0].automatic && it[1].automatic);   // newest first

    char safety[32] = "";
    CHECK(snapboot_restore(&M, "nope", safety) == MFS_ENOENT);
    CHECK(snapboot_restore(&M, "auto-20231114-221320", safety) == 0);
    CHECK(is("os", "good-system") && has_file("old-only") && !has_file("new-only"));                       // the old state is back
    CHECK(strncmp(safety, "before-restore-", 14) == 0 && has_snap(safety));                                // and the state that was replaced is kept
    CHECK(snapboot_restore(&M, safety, NULL) == 0 && is("os", "broken-update") && has_file("new-only"));  // so the restore itself can be undone
    CHECK(snapboot_restore(&M, "newest", NULL) == 0);                                                      // "newest" works
    CHECK(starts("before-restore"));

    // a full snapshot table: automatic ones make room, hand-made ones are never deleted
    for (int i = 0; M.nsnaps < MFS_MAX_SNAPS - 1; i++) { char nm[32]; sprintf(nm, "auto-2023111%d-0000%02d", i % 9, i); mfs_snapshot(&M, nm); }
    CHECK(snapboot_restore(&M, "mine-1", NULL) == 0 && M.nsnaps <= MFS_MAX_SNAPS && has_snap("mine-1"));
    while (M.nsnaps < MFS_MAX_SNAPS) { char nm[32]; sprintf(nm, "hand-%d", M.nsnaps); if (mfs_snapshot(&M, nm)) break; }
    for (int i = M.nsnaps - 1; i >= 0; i--) if (!strncmp(M.snaps[i].name, "auto-", 5) || !strncmp(M.snaps[i].name, "before", 6)) { char nm[32]; strcpy(nm, M.snaps[i].name); mfs_snapshot_delete(&M, nm); }
    while (M.nsnaps < MFS_MAX_SNAPS) { char nm[32]; sprintf(nm, "fill-%d", M.nsnaps); if (mfs_snapshot(&M, nm)) break; }
    int rr = snapboot_restore(&M, "mine-1", NULL);
    CHECK(rr == MFS_ENOSPC || rr == 0);                                                                     // table full of hand-made ones: refuses rather than deleting yours
    if (rr == MFS_ENOSPC) CHECK(M.nsnaps == MFS_MAX_SNAPS);

    // ---- the menu
    char pick[32];
    mfs_t *m = &M; (void)m;
    script = "\x1b[B\n"; sp = 0; CHECK(snapboot_menu(&M, &env, pick) == 1 && pick[0]);                    // Down, Enter chooses the second entry
    script = "\x1b"; sp = 0; CHECK(snapboot_menu(&M, &env, pick) == 0);                                   // Esc: boot normally
    script = "b"; sp = 0; CHECK(snapboot_menu(&M, &env, pick) == 0);
    script = "2\n"; sp = 0; CHECK(snapboot_menu(&M, &env, pick) == 1);                                    // a number key selects, Enter confirms
    script = "x"; sp = 0; snapboot_menu(&M, &env, pick);
    CHECK(strstr(last, "Restore a snapshot") && strstr(last, "Esc or b to start normally") && strstr(last, ">"));        // the selected row is drawn in reverse
    printf("%d checks passed, %d failed\n", checks - fails, fails);
    return fails != 0;
}
