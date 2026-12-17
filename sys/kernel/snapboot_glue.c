// SPDX-License-Identifier: BSD-3-Clause
// boot-time glue for snapboot.c: reads the kernel command line, shows the snapshot list on the screen with the real keyboard, restores, restarts
#include "snapboot.h"
#include "storage_mount.h"
#include "agni_init.h"
#include "power.h"
#include "vga.h"
#include "string.h"
#include "multiboot2.h"
#include "../drivers/hid.h"

extern mb2_info_t g_mb2;

static void sb_put(const char *s, int st) { if (st == 2) vga_puts_col(s, VGA_BLACK, VGA_LIGHT_GREY); else vga_puts(s); }
static int sb_key_nb(void) { hid_poll_all(); return (unsigned char)hid_getchar(); }
static int sb_key(void) { for (;;) { hid_poll_all(); int c = hid_getchar(); if (c) return (unsigned char)c; } }

static void report(int r, const char *name, const char *safety) {
    char m[120];
    if (r == 0) {
        k_strcpy(m, "restored snapshot "); k_strcat(m, name); k_strcat(m, " (the state before is kept as "); k_strcat(m, safety); k_strcat(m, "); restarting");
        agni_boot_line(m, AGNI_OK);
    } else {
        k_strcpy(m, "snapshot restore failed: "); k_strcat(m, r == MFS_ENOENT ? "no such snapshot (mfs snaps lists them)" : r == MFS_ENOSPC ? "the snapshot table is full of your own snapshots: delete one first (mfs delsnap <name>)" : "volume error, nothing was changed");
        agni_boot_line(m, AGNI_FAIL);
    }
}

// vesper.snapshot=<name|newest>: restore without asking. vesper.snapshots: let the user pick. Both restart the machine after a restore.
void snapboot_glue_run(void) {
    mfs_t *m = storage_root_mfs();
    const char *cl = g_mb2.cmdline;
    if (!m) return;
    const char *a = NULL;
    for (const char *p = cl; *p; p++) if (!k_strncmp(p, "vesper.snapshot=", 16) && (p == cl || p[-1] == ' ')) { a = p + 16; break; }
    char name[32], safety[32] = "";
    if (a) {
        size_t i = 0; while (a[i] && a[i] != ' ' && i < sizeof name - 1) { name[i] = a[i]; i++; } name[i] = 0;
        int r = snapboot_restore(m, name, safety); report(r, name, safety);
        if (r == 0) power_reboot();
        return;
    }
    bool menu = false;
    for (const char *p = cl; *p; p++) if (!k_strncmp(p, "vesper.snapshots", 16) && (p[16] == 0 || p[16] == ' ') && (p == cl || p[-1] == ' ')) menu = true;
    if (!menu) return;
    pager_env_t env = { vga_cols(), vga_rows(), sb_put, vga_clear, sb_key, sb_key_nb };
    hid_set_cursor_keys(true);
    int picked = snapboot_menu(m, &env, name);
    hid_set_cursor_keys(false);
    if (!picked) { agni_boot_line("starting normally: no snapshot restored", AGNI_INFO); return; }
    int r = snapboot_restore(m, name, safety); report(r, name, safety);
    if (r == 0) power_reboot();
}
