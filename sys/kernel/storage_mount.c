// SPDX-License-Identifier: BSD-3-Clause
#include "storage_mount.h"
#include "vfs.h"
#include "vga.h"
#include "string.h"
#include "athenalibc.h"
#include "diskfmt.h"
#include "rtc.h"
#include "debug.h"
#include "mfs_autosnap.h"
#include "../drivers/blk.h"

#define RAM_SECTORS 8192u                             // 4 MiB

static mfs_t g_mfs;
static u8 g_bitmap[MFS_BITMAP_BYTES];
static u8 g_spare_bitmap[MFS_BITMAP_BYTES];
static u8 ram_mem[RAM_SECTORS * 512] __attribute__((aligned(4096)));
static blk_dev_t ram_dev;
static bool persistent = false;
static char where[24] = "ram";
static char note[160];
const char *storage_mount_note(void) { return note; }

static int ram_rd(blk_dev_t *d, u64 lba, u32 n, void *b) { (void)d; k_memcpy(b, ram_mem + lba * 512, (size_t)n * 512); return 0; }
static int ram_wr(blk_dev_t *d, u64 lba, u32 n, const void *b) { (void)d; k_memcpy(ram_mem + lba * 512, b, (size_t)n * 512); return 0; }

mfs_t *storage_mfs(void) { return &g_mfs; }
bool storage_mfs_persistent(void) { return persistent; }
u8 *storage_spare_bitmap(void) { return g_spare_bitmap; }

u64 storage_clock(void) {
    rtc_time_t t;
    rtc_read(&t);
    // days from civil (Howard Hinnant), 32-bit friendly
    s32 y = (s32)t.year - (t.month <= 2);
    s32 era = (y >= 0 ? y : y - 399) / 400;
    u32 yoe = (u32)(y - era * 400);
    u32 mp = (t.month + 9) % 12;
    u32 doy = (153 * mp + 2) / 5 + t.day - 1;
    u32 doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    s32 days = era * 146097 + (s32)doe - 719468;
    if (days < 0) return 0;
    return (u64)days * 86400u + (u64)t.hour * 3600u + (u64)t.min * 60u + t.sec;
}

// finds the VesperOS data partition the installer made
static bool find_data_partition(blk_dev_t **dev, u64 *start, u64 *count) {
    static u8 s[2048];
    for (int i = 0; i < blk_count(); i++) {
        blk_dev_t *d = blk_get(i);
        if (d->sector_size != 512 || d->sectors < 64) continue;
        if (blk_read(d, 1, 1, s) == 0 && k_strncmp((const char *)s, "EFI PART", 8) == 0) {
            if (blk_read(d, 2, 4, s) != 0) continue;
            for (int e = 0; e < 16; e++) {
                const u8 *p = s + e * 128;
                bool same = true;
                for (int k = 0; k < 16; k++) if (p[k] != DF_GUID_VESPER_DATA[k]) same = false;
                if (!same) continue;
                u64 f = 0, l = 0;
                for (int k = 7; k >= 0; k--) { f = (f << 8) | p[32 + k]; l = (l << 8) | p[40 + k]; }
                if (l >= f && l < d->sectors) { *dev = d; *start = f; *count = l - f + 1; return true; }
            }
        } else if (blk_read(d, 0, 1, s) == 0 && s[510] == 0x55 && s[511] == 0xAA) {
            for (int e = 0; e < 4; e++) {
                const u8 *p = s + 446 + 16 * e;
                if (p[4] != 0xDA) continue;
                u32 f = (u32)p[8] | ((u32)p[9] << 8) | ((u32)p[10] << 16) | ((u32)p[11] << 24);
                u32 c = (u32)p[12] | ((u32)p[13] << 8) | ((u32)p[14] << 16) | ((u32)p[15] << 24);
                if (c && (u64)f + c <= d->sectors) { *dev = d; *start = f; *count = c; return true; }
            }
        }
    }
    return false;
}

static void mount_ram(void) {
    k_memset(&ram_dev, 0, sizeof ram_dev);
    k_strcpy(ram_dev.name, "ram0"); ram_dev.sectors = RAM_SECTORS; ram_dev.sector_size = 512; ram_dev.kind = BLK_KIND_TEST;
    ram_dev.read = ram_rd; ram_dev.write = ram_wr;
    if (mfs_format(&g_mfs, &ram_dev, 0, RAM_SECTORS, "live", g_bitmap, storage_clock) == 0) mfs_make_skeleton(&g_mfs);
    persistent = false;
    k_strcpy(where, "RAM");
}

// ---- automatic snapshots

static autosnap_cfg_t snapcfg;
static char snapnote[32];

static void autosnap_sync_hook(mfs_t *m, bool changed) {
    if (!persistent) return;
    if (changed) autosnap_load(m, &snapcfg);              // MFS.conf may be what just changed
    if (autosnap_check(m, &snapcfg, SNAP_TIMER, NULL) == 0 && changed) autosnap_check(m, &snapcfg, SNAP_CHANGE, NULL);
}

// at boot: free space first (old automatic snapshots go when the volume is short of space), then the integrity check if its time has come
static char spacenote[100];
const char *storage_space_note(void) { return spacenote; }
mfs_t *storage_root_mfs(void) { return persistent ? &g_mfs : NULL; }
static bool scrub_ran;
bool storage_scrub_ran(void) { return scrub_ran; }
int storage_scrub_boot(void) {                              // 0 nothing due or clean, <0 damage
    scrub_ran = false;
    if (!persistent || !mfs_scrub_due(&g_mfs, &snapcfg)) return 0;
    scrub_ran = true;
    return mfs_scrub_run(&g_mfs) == 0 ? 0 : -1;
}
const char *storage_autosnap_boot(void) {
    if (!persistent) return NULL;
    autosnap_load(&g_mfs, &snapcfg);
    spacenote[0] = 0;
    {   bool low; int n = autosnap_reclaim(&g_mfs, &snapcfg, &low);
        if (n > 0 || low) { k_snprintf(spacenote, sizeof spacenote, low ? "space: %d old automatic snapshot(s) deleted, still below %u%% free (free space or delete snapshots)" : "space: free space was below %u%%, %d old automatic snapshot(s) deleted", low ? n : (int)snapcfg.min_free_pct, low ? (int)snapcfg.min_free_pct : n); if (n > 0) mfs_commit(&g_mfs); } }
    snapnote[0] = 0;
    return autosnap_check(&g_mfs, &snapcfg, SNAP_TIMER, snapnote) == 1 ? snapnote : NULL;
}

void storage_autosnap_update(void) {
    if (!persistent) return;
    autosnap_load(&g_mfs, &snapcfg);
    autosnap_check(&g_mfs, &snapcfg, SNAP_UPDATE, NULL);
}

void storage_mount_boot(bool force_ram) {
    blk_dev_t *d; u64 start, count;
    persistent = false;
    note[0] = 0;
    if (!force_ram && find_data_partition(&d, &start, &count)) {
        int r = mfs_mount(&g_mfs, d, start, count, g_bitmap, storage_clock);
        if (r == 0) {
            persistent = true;
            k_snprintf(where, sizeof where, "%s", d->name);
            if (mfs_ensure_hierarchy(&g_mfs, NULL, NULL) == 0) mfs_commit(&g_mfs);     // a volume from an older release gains the directories and files of hier(7)
            else mfs_abort(&g_mfs);
        } else {
            k_snprintf(note, sizeof note, "VESPER DATA on %s is not a valid MFS volume (error %d): installed with the older installer? Reinstall. / is RAM only", d->name, r);
            blk_log(note);
            mount_ram();
        }
    } else {
        if (!force_ram && blk_count() > 0)
            k_snprintf(note, sizeof note, "no VESPER DATA partition on any disk (booted from the live ISO?): / is RAM only and is lost at reboot");
        mount_ram();
    }
    vfs_mount_mfs(vfs_root(), &g_mfs);                    // the volume IS the root filesystem
    dbg_puts("[mfs] mounted\n");
    if (persistent) vfs_set_sync_hook(autosnap_sync_hook);
}

// small files

int storage_file_read(const char *path, char *buf, int max) {
    u32 ino;
    int r = mfs_resolve(&g_mfs, MFS_ROOT_INO, path, true, &ino);
    if (r) return r;
    r = mfs_read(&g_mfs, ino, 0, buf, (u32)(max - 1));
    if (r >= 0) buf[r] = 0;
    return r;
}

// mkdir -p for every directory above the last component: /etc/agni/rc.conf and /var/lib/agni/... work on a volume that predates them
static int make_parents(const char *path) {
    u32 dir = MFS_ROOT_INO; const char *p = path;
    while (*p == '/') p++;
    for (;;) {
        char comp[MFS_NAME_MAX + 1]; size_t n = 0;
        while (p[n] && p[n] != '/') n++;
        if (!p[n] || n == 0 || n > MFS_NAME_MAX) return 0;            // the last component is the file itself
        for (size_t i = 0; i < n; i++) comp[i] = p[i];
        comp[n] = 0; p += n; while (*p == '/') p++;
        if (!*p) return 0;
        u32 ino; int r = mfs_lookup(&g_mfs, dir, comp, &ino);
        if (r == MFS_ENOENT) r = mfs_mkdir(&g_mfs, dir, comp, 0755, 0, 0, &ino);
        if (r) return r;
        dir = ino;
    }
}

int storage_file_write(const char *path, const char *text) {
    u32 dir, ino; char name[MFS_NAME_MAX + 1];
    { int pr = make_parents(path); if (pr) return pr; }
    int r = mfs_resolve_parent(&g_mfs, MFS_ROOT_INO, path, &dir, name);
    if (r) return r;
    r = mfs_lookup(&g_mfs, dir, name, &ino);
    if (r == MFS_ENOENT) r = mfs_create(&g_mfs, dir, name, 0644, 0, 0, &ino);
    if (r) return r;
    if ((r = mfs_truncate(&g_mfs, ino, 0))) return r;
    u32 len = (u32)k_strlen(text);
    if (len && (r = mfs_write(&g_mfs, ino, 0, text, len)) < 0) return r;
    return mfs_commit(&g_mfs);
}

bool storage_exists(const char *path) { u32 ino; return g_mfs.mounted && mfs_resolve(&g_mfs, MFS_ROOT_INO, path, true, &ino) == 0; }

int storage_touch(const char *path) {
    u32 dir, ino; char name[MFS_NAME_MAX + 1];
    if (!g_mfs.mounted) return -1;
    { int pr = make_parents(path); if (pr) return pr; }
    int r = mfs_resolve_parent(&g_mfs, MFS_ROOT_INO, path, &dir, name);
    if (r) return r;
    r = mfs_lookup(&g_mfs, dir, name, &ino);
    if (r == 0) return 0;
    if (r != MFS_ENOENT) return r;
    if ((r = mfs_create(&g_mfs, dir, name, 0644, 0, 0, &ino))) return r;
    return mfs_commit(&g_mfs);
}

int storage_remove(const char *path) {
    u32 dir, ino; char name[MFS_NAME_MAX + 1];
    if (!g_mfs.mounted) return -1;
    int r = mfs_resolve_parent(&g_mfs, MFS_ROOT_INO, path, &dir, name);
    if (r) return r == MFS_ENOENT ? 1 : r;
    r = mfs_lookup(&g_mfs, dir, name, &ino);
    if (r == MFS_ENOENT) return 1;
    if (r) return r;
    if ((r = mfs_unlink(&g_mfs, dir, name))) return r;
    return mfs_commit(&g_mfs) < 0 ? -1 : 0;
}

int storage_list(const char *path, void (*cb)(const char *name, void *arg), void *arg) {
    u32 dir; mfs_dirent_t e; u32 cookie = 0; int n = 0;
    if (!g_mfs.mounted) return -1;
    int r = mfs_resolve(&g_mfs, MFS_ROOT_INO, path, true, &dir);
    if (r) return r;
    while (mfs_readdir(&g_mfs, dir, &cookie, &e) > 0) {
        if (k_streq(e.name, ".") || k_streq(e.name, "..")) continue;
        cb(e.name, arg); n++;
    }
    return n;
}

// `volume` command: the VesperOS names for what MFS does. There is one volume today, "system", which is the root volume.
void storage_volume_command(int argc, char **argv) {
    const char *sub = argc > 1 ? argv[1] : "list";
    if (k_streq(sub, "list")) {
        vga_puts("NAME      MOUNTED AT   STATE\n");
        vga_puts(g_mfs.mounted ? (persistent ? "system    /            mounted, persistent\n" : "system    /            mounted, RAM only (lost at power-off)\n") : "system    -            not mounted\n");
        vga_puts("data      -            not created (named volumes besides system are not implemented yet)\n");
        vga_puts("archive   -            not created\n");
        return;
    }
    if (k_streq(sub, "mount") || k_streq(sub, "unmount")) { vga_puts("volume: mounting and unmounting named volumes is not implemented yet; only the system volume exists\n"); return; }
    if (argc < 3 || !k_streq(argv[2], "system")) {
        vga_puts("usage: volume list | info system | snapshot system <name> | snapshots system | rollback system <name> | delete system <name>\n");
        if (argc >= 3) vga_puts("volume: only \"system\" exists today\n");
        return;
    }
    char *av[4]; int n = 0; av[n++] = (char *)"mfs";
    if (k_streq(sub, "info")) { av[n++] = (char *)"info"; }
    else if (k_streq(sub, "snapshots")) { av[n++] = (char *)"snaps"; }
    else if (argc >= 4 && k_streq(sub, "snapshot")) { av[n++] = (char *)"snap"; av[n++] = argv[3]; }
    else if (argc >= 4 && k_streq(sub, "rollback")) { av[n++] = (char *)"rollback"; av[n++] = argv[3]; }
    else if (argc >= 4 && k_streq(sub, "delete")) { av[n++] = (char *)"delsnap"; av[n++] = argv[3]; }
    else { vga_puts("volume: missing snapshot name, or unknown subcommand\n"); return; }
    storage_mfs_command(n, av);
}

// `mfs` command

void storage_mfs_command(int argc, char **argv) {
    mfs_t *m = &g_mfs;
    if (!m->mounted) { vga_puts("mfs: no volume mounted\n"); return; }
    const char *sub = argc > 1 ? argv[1] : "info";
    if (k_streq(sub, "info")) {
        u64 tot, fr; mfs_statfs(m, &tot, &fr);
        char sz[24];
        vga_puts("MFS volume \""); vga_puts(m->label); vga_puts("\" mounted at / from "); vga_puts(where);
        vga_puts(persistent ? " (persistent)\n" : " (RAM only: lost at power-off)\n");
        blk_size_str(tot * MFS_BLOCK, sz, sizeof sz); vga_puts("  size      : "); vga_puts(sz); vga_putc('\n');
        blk_size_str(fr * MFS_BLOCK, sz, sizeof sz);  vga_puts("  free      : "); vga_puts(sz); vga_putc('\n');
        vga_puts("  transaction group: "); vga_put_dec((u32)m->cur_txg); vga_puts("   snapshots: "); vga_put_dec((u32)m->nsnaps); vga_putc('\n');
        vga_puts("  every block is checksummed; a commit is one atomic write ('sync' to commit now)\n");
        return;
    }
    if (k_streq(sub, "sync")) { int r = mfs_commit(m); vga_puts(r ? "mfs: commit failed\n" : "committed\n"); return; }
    if (k_streq(sub, "snaps")) {
        if (!m->nsnaps) vga_puts("no snapshots\n");
        for (int i = 0; i < m->nsnaps; i++) {
            char tm[20]; autosnap_fmt_time(m->snaps[i].time, tm);
            vga_puts("  "); vga_puts(m->snaps[i].name);
            for (size_t k = k_strlen(m->snaps[i].name); k < 24; k++) vga_putc(' ');
            vga_puts(m->snaps[i].time ? tm : "(no clock)"); vga_puts("  txg "); vga_put_dec((u32)m->snaps[i].txg); vga_putc('\n');
        }
        return;
    }
    if (k_streq(sub, "autosnap")) {
        autosnap_load(m, &snapcfg);
        if (argc > 2 && k_streq(argv[2], "now")) {
            char nm[32] = "";
            if (!persistent) { vga_puts("mfs: this is a RAM volume, install to get snapshots that survive a reboot\n"); return; }
            autosnap_cfg_t c = snapcfg;                           // "now" ignores the gap, but still honours snapshots_enable and rotation
            c.on_change = true; c.change_gap_min = 0;
            int q = autosnap_check(m, &c, SNAP_CHANGE, nm);
            if (q == 1) { vga_puts("snapshot "); vga_puts(nm); vga_puts(" taken\n"); }
            else if (q == 0) vga_puts("mfs: nothing taken (clock not set, or a snapshot with this second's name exists)\n");
            else vga_puts("mfs: snapshot failed\n");
            return;
        }
        vga_puts_col("-- automatic snapshots (" MFS_CONF_PATH ") --\n", VGA_LIGHT_CYAN, VGA_BLACK);
        char l[96];
        vga_puts(snapcfg.enabled ? "  enabled        : yes\n" : "  enabled        : NO (snapshots_enable)\n");
        k_snprintf(l, sizeof l, "  every          : %u day(s)\n", snapcfg.interval_days); vga_puts(l);
        k_snprintf(l, sizeof l, "  on change      : %s (gap %u min)\n", snapcfg.on_change ? "yes" : "no", snapcfg.change_gap_min); vga_puts(l);
        k_snprintf(l, sizeof l, "  on update      : %s\n", snapcfg.on_update ? "yes" : "no"); vga_puts(l);
        k_snprintf(l, sizeof l, "  keep           : %u timed, %u change/update\n", snapcfg.keep_timer, snapcfg.keep_change); vga_puts(l);
        k_snprintf(l, sizeof l, "  free space     : %u%% (old automatic snapshots go below %u%%)\n", autosnap_free_percent(m), snapcfg.min_free_pct); vga_puts(l);
        k_snprintf(l, sizeof l, "  integrity scrub: every %u day(s) (0 = never); 'mfs scrub' now\n", snapcfg.scrub_days); vga_puts(l);
        u64 due = autosnap_next_due(m, &snapcfg);
        if (due) { char tm[20]; autosnap_fmt_time(due, tm); vga_puts("  next timed one : "); vga_puts(tm); vga_puts(" UTC\n"); }
        int n = 0; for (int i = 0; i < m->nsnaps; i++) if (autosnap_is_auto(m->snaps[i].name)) n++;
        k_snprintf(l, sizeof l, "  automatic now  : %d of %d snapshot(s) ('mfs snaps' lists them, 'mfs autosnap now' takes one)\n", n, m->nsnaps); vga_puts(l);
        return;
    }
    if (k_streq(sub, "scrub")) {                              // verify every block now, log it, restart the schedule
        vga_puts("scrub: reading every block and verifying its checksum... ");
        int r = mfs_scrub_run(m);
        if (r == 0) vga_puts_col("clean\n", VGA_LIGHT_GREEN, VGA_BLACK); else { vga_puts_col("DAMAGE FOUND\n", VGA_LIGHT_RED, VGA_BLACK); vga_puts("see /var/log/mfs-scrub.log; 'mfs snaps' and 'mfs rollback <name>' return to a snapshot that is still good\n"); }
        return;
    }
    if (k_streq(sub, "check")) {
        vga_puts("verifying every block checksum... ");
        int r = mfs_check(m);
        vga_puts(r == 0 ? "clean\n" : "ERRORS FOUND\n");
        return;
    }
    if (argc < 3) { vga_puts("usage: mfs <info|sync|snaps|autosnap [now]|check|snap <name>|rollback <name>|delsnap <name>>\n"); return; }
    int r;
    if (k_streq(sub, "snap"))          r = mfs_snapshot(m, argv[2]);
    else if (k_streq(sub, "rollback")) r = mfs_snapshot_rollback(m, argv[2]);
    else if (k_streq(sub, "delsnap"))  r = mfs_snapshot_delete(m, argv[2]);
    else { vga_puts("mfs: unknown subcommand\n"); return; }
    if (r == 0) vga_puts("done\n");
    else if (r == MFS_EEXIST) vga_puts("mfs: a snapshot with that name exists\n");
    else if (r == MFS_ENOENT) vga_puts("mfs: no such snapshot\n");
    else { vga_puts("mfs: failed"); if (m->tainted) { vga_puts(" - rolling back to the last commit"); mfs_abort(m); } vga_putc('\n'); }
}
