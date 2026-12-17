// SPDX-License-Identifier: BSD-3-Clause
#include "mfs_autosnap.h"
#include "rcconf.h"
#include "string.h"

#define CLOCK_MIN 1577836800ull                           // 2020-01-01: an earlier clock is the unset RTC, not a date

void autosnap_defaults(autosnap_cfg_t *c) {
    c->enabled = true; c->on_change = true; c->on_update = true;
    c->interval_days = 2; c->change_gap_min = 10; c->keep_timer = 8; c->keep_change = 8; c->min_free_pct = 15; c->scrub_days = 30;
}

static rc_conf_t rc;                                      // kernel is single threaded, one parse at a time

static u32 num(const char *v, u32 dflt, u32 lo, u32 hi) {
    if (!*v) return dflt;
    u32 x = 0;
    for (; *v; v++) { if (*v < '0' || *v > '9') return dflt; x = x * 10 + (u32)(*v - '0'); if (x > 1000000) return dflt; }
    return x < lo ? lo : (x > hi ? hi : x);
}
static bool flag(const rc_conf_t *c, const char *key, bool dflt) {
    const rc_entry_t *e = rc_find(c, key);
    int b = e ? rc_bool(e->val) : -1;
    return b < 0 ? dflt : b == 1;
}

void autosnap_parse(autosnap_cfg_t *c, const char *text) {
    autosnap_defaults(c);
    rc_parse(&rc, text, NULL);
    c->enabled = flag(&rc, "snapshots_enable", c->enabled);
    c->on_change = flag(&rc, "snapshot_on_change", c->on_change);
    c->on_update = flag(&rc, "snapshot_on_update", c->on_update);
    const rc_entry_t *e;
    if ((e = rc_find(&rc, "snapshot_interval_days")))       c->interval_days = num(e->val, c->interval_days, 0, 3650);
    if ((e = rc_find(&rc, "snapshot_change_gap_minutes")))  c->change_gap_min = num(e->val, c->change_gap_min, 0, 100000);
    if ((e = rc_find(&rc, "snapshot_keep_timer")))          c->keep_timer = num(e->val, c->keep_timer, 1, 12);
    if ((e = rc_find(&rc, "snapshot_keep_change")))         c->keep_change = num(e->val, c->keep_change, 1, 12);
    if ((e = rc_find(&rc, "snapshot_min_free_percent")))    c->min_free_pct = num(e->val, c->min_free_pct, 5, 50);
    if ((e = rc_find(&rc, "scrub_interval_days")))          c->scrub_days = num(e->val, c->scrub_days, 0, 3650);
}

int autosnap_load(mfs_t *m, autosnap_cfg_t *c) {
    static char buf[1024];
    u32 ino;
    autosnap_defaults(c);
    if (mfs_resolve(m, MFS_ROOT_INO, MFS_CONF_PATH, true, &ino) != 0) return 1;
    int n = mfs_read(m, ino, 0, buf, sizeof buf - 1);
    if (n < 0) return 1;
    buf[n] = 0;
    autosnap_parse(c, buf);
    return 0;
}

// ---- names

bool autosnap_is_auto(const char *n) {
    return !k_strncmp(n, "auto-", 5) || !k_strncmp(n, "chg-", 4) || !k_strncmp(n, "upd-", 4);
}
static bool in_group(const char *n, bool timer_group) {
    return timer_group ? !k_strncmp(n, "auto-", 5) : (!k_strncmp(n, "chg-", 4) || !k_strncmp(n, "upd-", 4));
}

static void civil(u64 t, u32 *y, u32 *mo, u32 *d, u32 *h, u32 *mi, u32 *s) {
    // 32-bit arithmetic only, kept from the days of the 32-bit kernel (no libgcc needed)
    u32 t32 = t > 0xFFFFFFFFull ? 0xFFFFFFFFu : (u32)t;   // epoch seconds fit in 32 bits until 2106
    u32 secs = t32 % 86400u;
    u32 days = t32 / 86400u;
    *h = secs / 3600; *mi = (secs / 60) % 60; *s = secs % 60;
    u32 z = days + 719468u;                               // Howard Hinnant's civil_from_days
    u32 era = z / 146097u, doe = z - era * 146097u;
    u32 yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    u32 yy = yoe + era * 400u;
    u32 doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    u32 mp = (5u * doy + 2u) / 153u;
    *d = doy - (153u * mp + 2u) / 5u + 1u;
    *mo = mp < 10 ? mp + 3u : mp - 9u;
    *y = yy + (*mo <= 2 ? 1u : 0u);
}

static char *put(char *p, u32 v, int digits) { for (int i = digits - 1; i >= 0; i--) { p[i] = (char)('0' + v % 10); v /= 10; } return p + digits; }

void autosnap_fmt_time(u64 t, char out[20]) {
    u32 y, mo, d, h, mi, s; civil(t, &y, &mo, &d, &h, &mi, &s);
    char *p = out;
    p = put(p, y, 4); *p++ = '-'; p = put(p, mo, 2); *p++ = '-'; p = put(p, d, 2); *p++ = ' ';
    p = put(p, h, 2); *p++ = ':'; p = put(p, mi, 2); *p++ = ':'; p = put(p, s, 2); *p = 0;
}

static void make_name(char *out, snap_kind_t k, u64 t) {
    u32 y, mo, d, h, mi, s; civil(t, &y, &mo, &d, &h, &mi, &s);
    const char *pre = k == SNAP_TIMER ? "auto-" : (k == SNAP_CHANGE ? "chg-" : "upd-");
    char *p = out;
    while (*pre) *p++ = *pre++;
    p = put(p, y, 4); p = put(p, mo, 2); p = put(p, d, 2); *p++ = '-'; p = put(p, h, 2); p = put(p, mi, 2); p = put(p, s, 2); *p = 0;
}

// ---- policy

static u64 newest(const mfs_t *m, bool timer_group, bool any_group) {
    u64 best = 0;
    for (int i = 0; i < m->nsnaps; i++) {
        const char *n = m->snaps[i].name;
        if (any_group ? !autosnap_is_auto(n) : !in_group(n, timer_group)) continue;
        if (m->snaps[i].time > best) best = m->snaps[i].time;
    }
    return best;
}

u64 autosnap_next_due(const mfs_t *m, const autosnap_cfg_t *c) {
    if (!c->enabled || c->interval_days == 0) return 0;
    u64 last = newest(m, true, false);
    return last ? last + (u64)c->interval_days * 86400u : 0;
}

static int count_group(const mfs_t *m, bool timer_group) {
    int n = 0;
    for (int i = 0; i < m->nsnaps; i++) if (in_group(m->snaps[i].name, timer_group)) n++;
    return n;
}

// deletes the oldest automatic snapshot of a group (any_group: of either); false if there is none
static int drop_oldest(mfs_t *m, bool timer_group, bool any_group) {
    for (int i = 0; i < m->nsnaps; i++) {
        const char *n = m->snaps[i].name;
        if (any_group ? !autosnap_is_auto(n) : !in_group(n, timer_group)) continue;
        char nm[32]; k_strcpy(nm, n);
        return mfs_snapshot_delete(m, nm) == 0 ? 1 : -1;
    }
    return 0;
}

u32 autosnap_free_percent(const mfs_t *m) {
    u64 total, fr; mfs_statfs((mfs_t *)m, &total, &fr);
    return total ? (u32)(fr * 100 / total) : 100;
}

// the oldest automatic snapshot of any kind
static int drop_oldest_auto(mfs_t *m) {
    int best = -1;
    for (int i = 0; i < m->nsnaps; i++) if (autosnap_is_auto(m->snaps[i].name) && (best < 0 || m->snaps[i].time < m->snaps[best].time)) best = i;
    if (best < 0) return 0;
    char nm[32]; k_strcpy(nm, m->snaps[best].name);
    return mfs_snapshot_delete(m, nm) == 0 ? 1 : -1;
}

int autosnap_reclaim(mfs_t *m, const autosnap_cfg_t *c, bool *still_low) {
    int dropped = 0;
    if (still_low) *still_low = false;
    if (!m->mounted || m->tainted) return 0;
    while (autosnap_free_percent(m) < c->min_free_pct) {
        int r = drop_oldest_auto(m);
        if (r < 0) return dropped;
        if (r == 0) { if (still_low) *still_low = true; break; }
        dropped++;
    }
    return dropped;
}

int autosnap_check(mfs_t *m, const autosnap_cfg_t *c, snap_kind_t kind, char *name_out) {
    if (!m->mounted || m->tainted || !c->enabled || !m->clock) return 0;
    { bool low; autosnap_reclaim(m, c, &low); if (low) return 0; }      // no new snapshot while the volume is short of space
    u64 now = m->clock();
    if (now < CLOCK_MIN) return 0;
    bool timer_group = kind == SNAP_TIMER;
    if (kind == SNAP_TIMER) {
        if (c->interval_days == 0) return 0;
        u64 last = newest(m, true, false);
        if (last && now >= last && now - last < (u64)c->interval_days * 86400u) return 0;
    } else if (kind == SNAP_CHANGE) {
        if (!c->on_change) return 0;
        u64 last = newest(m, false, true);                // the gap counts from the newest automatic snapshot of any kind
        if (last && now >= last && now - last < (u64)c->change_gap_min * 60u) return 0;
    } else if (!c->on_update) return 0;

    char name[32];
    make_name(name, kind, now);
    for (int i = 0; i < m->nsnaps; i++) if (k_streq(m->snaps[i].name, name)) return 0;     // same second: already have it
    u32 keep = timer_group ? c->keep_timer : c->keep_change;
    while ((u32)count_group(m, timer_group) >= keep) { int r = drop_oldest(m, timer_group, false); if (r <= 0) return r < 0 ? MFS_EIO : 0; }
    while (m->nsnaps >= MFS_MAX_SNAPS) {                  // the table is full of hand-made snapshots plus the other group: make room
        int r = drop_oldest(m, false, true);
        if (r == 0) return MFS_ENOSPC;
        if (r < 0) return MFS_EIO;
    }
    int r = mfs_snapshot(m, name);
    if (r) return r;
    if (name_out) k_strcpy(name_out, name);
    return 1;
}
