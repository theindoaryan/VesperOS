// SPDX-License-Identifier: BSD-3-Clause
#include "snapboot.h"
#include "mfs_autosnap.h"
#include "string.h"

int snapboot_list(mfs_t *m, snapboot_item_t *out, int max) {
    int n = 0;
    for (int i = 0; i < m->nsnaps && n < max; i++) { k_strcpy(out[n].name, m->snaps[i].name); out[n].time = m->snaps[i].time; out[n].automatic = autosnap_is_auto(m->snaps[i].name); n++; }
    for (int i = 1; i < n; i++) {                                              // insertion sort, newest first (stable for equal times: later in the table first)
        snapboot_item_t t = out[i]; int j = i - 1;
        while (j >= 0 && out[j].time <= t.time) { out[j + 1] = out[j]; j--; }
        out[j + 1] = t;
    }
    return n;
}

static bool exists(mfs_t *m, const char *n) { for (int i = 0; i < m->nsnaps; i++) if (k_streq(m->snaps[i].name, n)) return true; return false; }

int snapboot_restore(mfs_t *m, const char *name, char *safety_out) {
    static snapboot_item_t items[SNAPBOOT_MAX]; char target[32];
    int n = snapboot_list(m, items, SNAPBOOT_MAX);
    if (n == 0) return MFS_ENOENT;
    if (k_streq(name, "newest")) k_strcpy(target, items[0].name); else { if (k_strlen(name) >= sizeof target) return MFS_ENOENT; k_strcpy(target, name); }
    if (!exists(m, target)) return MFS_ENOENT;
    // a slot for the safety snapshot: use up the oldest automatic one if the table is full; hand-made snapshots are never deleted
    while (m->nsnaps >= MFS_MAX_SNAPS) {
        int best = -1; for (int i = 0; i < m->nsnaps; i++) if (autosnap_is_auto(m->snaps[i].name) && !k_streq(m->snaps[i].name, target) && (best < 0 || m->snaps[i].time < m->snaps[best].time)) best = i;
        if (best < 0) return MFS_ENOSPC;
        char nm[32]; k_strcpy(nm, m->snaps[best].name); if (mfs_snapshot_delete(m, nm)) return MFS_EIO;
    }
    char safety[32] = "before-restore"; u64 now = m->clock ? m->clock() : 0;
    if (now >= 1577836800ull) {                                                // "before-restore-YYYYMMDD-HHMMSS" from "YYYY-MM-DD HH:MM:SS"
        char tm[20]; autosnap_fmt_time(now, tm); size_t o = 14; safety[o++] = '-';
        for (int i = 0; tm[i]; i++) { if (tm[i] == '-' || tm[i] == ':') continue; safety[o++] = tm[i] == ' ' ? '-' : tm[i]; }
        safety[o] = 0;
    }
    for (int k = 2; exists(m, safety) && k < 10; k++) { size_t l = k_strlen(safety); if (l + 3 < sizeof safety) { safety[l] = '-'; safety[l + 1] = (char)('0' + k); safety[l + 2] = 0; } }
    int r = mfs_snapshot(m, safety);
    if (r) return r;
    if ((r = mfs_snapshot_rollback(m, target))) return r;
    if (mfs_commit(m) < 0) return MFS_EIO;
    if (safety_out) k_strcpy(safety_out, safety);
    return 0;
}

static void line(const pager_env_t *e, const char *s, int style) { e->put(s, style); }

int snapboot_menu(mfs_t *m, const pager_env_t *env, char *chosen) {
    static snapboot_item_t items[SNAPBOOT_MAX];
    int n = snapboot_list(m, items, SNAPBOOT_MAX), sel = 0, top = 0;
    if (n == 0) return 0;
    int rows = env->rows - 6 < 4 ? 4 : env->rows - 6;
    for (;;) {
        env->clear();
        line(env, "\n  Restore a snapshot\n\n", 0);
        line(env, "  Pick the state of the system to go back to. The current state is saved first (as before-restore-...), so this can be undone.\n", 0);
        line(env, "  Up/Down or 1-9 to choose, Enter to restore and restart, Esc or b to start normally.\n\n", 0);
        if (sel < top) top = sel; if (sel >= top + rows) top = sel - rows + 1;
        for (int i = top; i < n && i < top + rows; i++) {
            char l[100], tm[20]; autosnap_fmt_time(items[i].time, tm);
            int o = 0; l[o++] = ' '; l[o++] = ' '; l[o++] = (i - top) < 9 ? (char)('1' + (i - top)) : ' '; l[o++] = ' '; l[o++] = ' ';
            for (const char *s = items[i].time ? tm : "(no clock)      "; *s && o < 30; s++) l[o++] = *s;
            while (o < 31) l[o++] = ' ';
            for (const char *s = items[i].name; *s && o < 62; s++) l[o++] = *s;
            while (o < 64) l[o++] = ' ';
            for (const char *s = items[i].automatic ? "automatic" : "yours"; *s && o < 80; s++) l[o++] = *s;
            while (o < env->cols - 3 && o < (int)sizeof l - 3) l[o++] = ' ';
            l[o++] = '\n'; l[o] = 0;
            line(env, l, i == sel ? 2 : 0);
        }
        int k = pager_getkey(env);
        if (k == PK_UP || k == 'k') { if (sel > 0) sel--; }
        else if (k == PK_DOWN || k == 'j') { if (sel < n - 1) sel++; }
        else if (k >= '1' && k <= '9' && top + (k - '1') < n) { sel = top + (k - '1'); }
        else if (k == PK_HOME) sel = 0; else if (k == PK_END) sel = n - 1;
        else if (k == '\n' || k == '\r') { k_strcpy(chosen, items[sel].name); env->clear(); return 1; }
        else if (k == 27 || k == 'b' || k == 'q') { env->clear(); return 0; }
    }
}
