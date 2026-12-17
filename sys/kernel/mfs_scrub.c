// SPDX-License-Identifier: BSD-3-Clause
// periodic integrity check of an MFS volume: reads and verifies every block (mfs_check) on a schedule and keeps a log. Additive: the on-disk
// format is untouched; the two small files it keeps are ordinary files on the volume.
#include "mfs_autosnap.h"
#include "string.h"

#define LAST  "/var/lib/mfs/last-scrub"
#define LOG   "/var/log/mfs-scrub.log"
#define CLOCK_MIN 1577836800ull

static int put_file(mfs_t *m, const char *path, const char *text, u32 len) {
    u32 dir, ino; char name[MFS_NAME_MAX + 1]; char tmp[96]; k_strcpy(tmp, path);
    // make the directories (var, var/lib, var/lib/mfs ...)
    u32 d = MFS_ROOT_INO; char *p = tmp + 1;
    for (;;) {
        char *e = p; while (*e && *e != '/') e++;
        if (!*e) { k_strcpy(name, p); break; }
        *e = 0; int r = mfs_lookup(m, d, p, &ino); if (r == MFS_ENOENT) r = mfs_mkdir(m, d, p, 0755, 0, 0, &ino); if (r) return r; d = ino; p = e + 1;
    }
    dir = d;
    int r = mfs_lookup(m, dir, name, &ino);
    if (r == MFS_ENOENT) r = mfs_create(m, dir, name, 0644, 0, 0, &ino); else if (!r) r = mfs_truncate(m, ino, 0);
    if (r) return r;
    r = mfs_write(m, ino, 0, text, len);
    return r < 0 ? r : 0;
}

static void num_str(u64 v, char *out) { char t[24]; int n = 0; if (!v) t[n++] = '0'; while (v) { t[n++] = (char)('0' + v % 10); v /= 10; } for (int i = 0; i < n; i++) out[i] = t[n - 1 - i]; out[n] = 0; }

static u64 read_last(mfs_t *m) {
    u32 ino; char b[24]; if (mfs_resolve(m, MFS_ROOT_INO, LAST, true, &ino)) return 0;
    int n = mfs_read(m, ino, 0, b, sizeof b - 1); if (n <= 0) return 0; b[n] = 0;
    u64 v = 0; for (int i = 0; b[i] >= '0' && b[i] <= '9'; i++) v = v * 10 + (u64)(b[i] - '0');
    return v;
}

bool mfs_scrub_due(mfs_t *m, const autosnap_cfg_t *c) {
    if (!m->mounted || m->tainted || !m->clock || c->scrub_days == 0) return false;
    u64 now = m->clock(); if (now < CLOCK_MIN) return false;
    u64 last = read_last(m);
    if (!last) { char b[24]; num_str(now, b); if (put_file(m, LAST, b, (u32)k_strlen(b)) == 0) mfs_commit(m); return false; }
    return now >= last && now - last >= (u64)c->scrub_days * 86400u;
}

int mfs_scrub_run(mfs_t *m) {
    int r = mfs_check(m);
    u64 now = m->clock ? m->clock() : 0;
    char b[24], tm[20], line[160]; num_str(now, b);
    if (now >= CLOCK_MIN) put_file(m, LAST, b, (u32)k_strlen(b));
    // log: keep the file short, newest entries last
    static char log[4096]; u32 ino; int n = 0;
    if (mfs_resolve(m, MFS_ROOT_INO, LOG, true, &ino) == 0) n = mfs_read(m, ino, 0, log, sizeof log - 200);
    if (n < 0) n = 0;
    if (n > 3000) { int cut = n - 3000; while (cut < n && log[cut] != '\n') cut++; if (cut < n) cut++; k_memcpy(log, log + cut, (size_t)(n - cut)); n -= cut; }
    autosnap_fmt_time(now, tm);
    k_strcpy(line, now >= CLOCK_MIN ? tm : "(no clock)"); k_strcat(line, r == 0 ? "  scrub: clean\n" : "  scrub: DAMAGE FOUND (mfs_check error ");
    if (r != 0) { char e[16]; num_str((u64)(r < 0 ? -r : r), e); k_strcat(line, "-"); k_strcat(line, e); k_strcat(line, ")\n"); }
    k_memcpy(log + n, line, k_strlen(line)); n += (int)k_strlen(line);
    put_file(m, LOG, log, (u32)n);
    mfs_commit(m);
    return r;
}
