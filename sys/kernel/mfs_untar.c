// SPDX-License-Identifier: BSD-3-Clause
#include "mfs_untar.h"
#include "string.h"

// true if some component of the path is ".."
static bool k_strstr_dotdot(const char *p) {
    for (const char *c = p; *c; ) {
        const char *e = c; while (*e && *e != '/') e++;
        if (e - c == 2 && c[0] == '.' && c[1] == '.') return true;
        c = *e ? e + 1 : e;
    }
    return false;
}
static u32 oct(const char *p, int n) { u32 v = 0; for (int i = 0; i < n && p[i] >= '0' && p[i] <= '7'; i++) v = v * 8 + (u32)(p[i] - '0'); return v; }

// directory inode of "a/b/c" below the root; with make = false stops at the parent of the last component
static int walk(mfs_t *m, char *path, bool include_last, u32 *out) {
    u32 dir = MFS_ROOT_INO; char *p = path;
    while (*p) {
        char *e = p; while (*e && *e != '/') e++;
        bool last = (*e == 0);
        if (last && !include_last) break;
        char save = *e; *e = 0;
        if (*p && k_strcmp(p, ".")) {
            u32 ino; int r = mfs_lookup(m, dir, p, &ino);
            if (r == MFS_ENOENT) r = mfs_mkdir(m, dir, p, 0755, 0, 0, &ino);
            if (r) { *e = save; return r; }
            dir = ino;
        }
        *e = save;
        if (!save) break;
        p = e + 1;
    }
    *out = dir;
    return 0;
}

int mfs_untar(mfs_t *m, const u8 *tar, u32 len) {
    int made = 0;
    static char path[220];
    for (u32 off = 0; off + 512 <= len;) {
        const char *h = (const char *)tar + off;
        if (h[0] == 0) break;                                                  // a zero block ends the archive
        u32 size = oct(h + 124, 12), mode = oct(h + 100, 8) & 07777; char type = h[156];
        u32 n = 0;
        if (h[345]) { for (int i = 0; i < 155 && h[345 + i] && n < sizeof path - 2; i++) path[n++] = h[345 + i]; path[n++] = '/'; }
        for (int i = 0; i < 100 && h[i] && n < sizeof path - 1; i++) path[n++] = h[i];
        path[n] = 0;
        const u8 *data = tar + off + 512;
        u32 blocks = (size + 511) & ~511u;
        if ((u64)off + 512 + blocks > (u64)len + 511) break;                    // truncated archive
        off += 512 + blocks;
        char *p = path; while (p[0] == '.' && p[1] == '/') p += 2; while (*p == '/') p++;
        size_t pl = k_strlen(p); while (pl && p[pl - 1] == '/') p[--pl] = 0;
        if (!*p || !k_strcmp(p, ".") || k_strstr_dotdot(p)) continue;           // never follow ".." out of the volume
        u32 dir, ino; int r;
        if (type == '5') { if ((r = walk(m, p, true, &dir)) < 0) return r; mfs_chmod(m, dir, mode); continue; }
        if ((r = walk(m, p, false, &dir)) < 0) return r;
        const char *name = p; for (const char *q = p; *q; q++) if (*q == '/') name = q + 1;
        if (k_strlen(name) > MFS_NAME_MAX) continue;
        r = mfs_lookup(m, dir, name, &ino);
        if (r == 0 && !k_strncmp(p, "etc/", 4)) continue;                       // the host's own configuration wins
        if (type == '2') {
            if (r == MFS_ENOENT) { char t[101]; for (int i = 0; i < 100; i++) t[i] = h[157 + i]; t[100] = 0; if (mfs_symlink(m, dir, name, t, 0, 0, &ino) == 0) made++; }
            continue;
        }
        if (type != '0' && type != 0) continue;
        if (r == 0) { if ((r = mfs_truncate(m, ino, 0))) continue; }
        else if (r == MFS_ENOENT) { if ((r = mfs_create(m, dir, name, mode ? mode : 0644, 0, 0, &ino))) return r; }
        else return r;
        u32 done = 0;
        while (done < size) {
            u32 chunk = size - done > 32768 ? 32768 : size - done;
            int w = mfs_write(m, ino, done, data + done, chunk);
            if (w <= 0) return w < 0 ? w : MFS_ENOSPC;
            done += (u32)w;
        }
        mfs_chmod(m, ino, mode ? mode : 0644);
        made++;
    }
    return made;
}
