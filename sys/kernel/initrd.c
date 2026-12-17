// SPDX-License-Identifier: BSD-3-Clause
// ustar reader for the base archive: directories, regular files, symlinks. Never overwrites a file that already exists under /etc
// (a volume keeps its own /etc/agni/rc.conf, passwd, aegis.conf ...). Modes are applied with mfs_chmod.
#include "initrd.h"
#include "vfs.h"
#include "mfsfs.h"
#include "string.h"
#include "multiboot2.h"
#include "debug.h"
extern mb2_info_t g_mb2;

static u32 oct(const char *p, int n) { u32 v = 0; for (int i = 0; i < n && p[i] >= '0' && p[i] <= '7'; i++) v = v * 8 + (u32)(p[i] - '0'); return v; }

// make every directory of "a/b/c" (not the last component when `leaf` is false); returns the directory node
static vfs_node_t *ensure_dirs(char *path, bool include_last) {
    vfs_node_t *d = vfs_root();
    char *p = path;
    while (*p) {
        char *e = p; while (*e && *e != '/') e++;
        bool last = (*e == 0);
        if (last && !include_last) break;
        char save = *e; *e = 0;
        if (*p) {
            vfs_node_t *c = vfs_find_child(d, p);
            if (!c) { vfs_node_t *nn = 0; if (vfs_mkdir_on_mfs(d, p, &nn) || !nn) { *e = save; return 0; } c = nn; }
            d = c;
        }
        *e = save;
        if (!save) break;
        p = e + 1;
    }
    return d;
}
static const char *leaf(const char *path) { const char *l = path; for (const char *p = path; *p; p++) if (*p == '/' && p[1]) l = p + 1; return l; }

int initrd_unpack_mem(const u8 *tar, u32 len) {
    int made = 0;
    for (u32 off = 0; off + 512 <= len;) {
        const char *h = (const char *)tar + off;
        if (h[0] == 0) break;                                              // end of archive: a zero block
        u32 size = oct(h + 124, 12), mode = oct(h + 100, 8) & 07777; char type = h[156];
        char path[200]; u32 n = 0;
        if (h[345]) { for (int i = 0; i < 155 && h[345 + i] && n < sizeof path - 2; i++) path[n++] = h[345 + i]; path[n++] = '/'; }
        for (int i = 0; i < 100 && h[i] && n < sizeof path - 1; i++) path[n++] = h[i];
        path[n] = 0;
        const u8 *data = tar + off + 512;
        off += 512 + ((size + 511) & ~511u);
        if (off > len + 511) break;
        char *p = path; while (p[0] == '.' && p[1] == '/') p += 2; while (*p == '/') p++;
        size_t pl = k_strlen(p); while (pl && p[pl - 1] == '/') p[--pl] = 0;
        if (!*p || !k_strcmp(p, ".")) continue;
        if (type == '5') {
            vfs_node_t *d = ensure_dirs(p, true);
            if (d && d->on_mfs && vfs_mfs()) mfs_chmod(vfs_mfs(), d->mfs_ino, mode);
            continue;
        }
        vfs_node_t *dir = ensure_dirs(p, false);
        if (!dir) { dbg_puts("[initrd] cannot make the directory of "); dbg_puts(p); dbg_puts("\n"); continue; }
        const char *name = leaf(p);
        vfs_node_t *old = vfs_find_child(dir, name);
        if (old && !k_strncmp(p, "etc/", 4)) continue;                     // configuration on the volume wins
        if (type == '2') { if (!old) { char t[101]; for (int i = 0; i < 100; i++) t[i] = h[157 + i]; t[100] = 0; if (!vfs_symlink_on_mfs(dir, name, t)) made++; } continue; }
        if (type != '0' && type != 0) continue;
        vfs_node_t *f = 0;
        if (old) { if (old->type != VFS_FILE || !old->on_mfs) continue; vfs_truncate(old, 0); f = old; }
        else if (vfs_create(dir, name, &f) || !f) { dbg_puts("[initrd] cannot create "); dbg_puts(p); dbg_puts("\n"); continue; }
        u32 done = 0; bool bad = false;
        while (done < size) {                                              // mfs_write may take less than asked: keep going until it is all there
            u32 chunk = size - done > 32768 ? 32768 : size - done;
            int w = vfs_write(f, done, data + done, chunk);
            if (w <= 0) { bad = true; break; }
            done += (u32)w;
        }
        if (bad) { dbg_puts("[initrd] write failed (volume full?): "); dbg_puts(p); dbg_puts("\n"); continue; }
        if (vfs_mfs()) mfs_chmod(vfs_mfs(), f->mfs_ino, mode);
        made++;
    }
    vfs_sync();
    return made;
}

bool initrd_present(void) { for (int i = 0; i < g_mb2.mod_count; i++) if (k_streq(g_mb2.mods[i].name, "base")) return true; return false; }
int initrd_unpack(void) {
    for (int i = 0; i < g_mb2.mod_count; i++)
        if (k_streq(g_mb2.mods[i].name, "base"))
            return initrd_unpack_mem((const u8 *)(uptr)g_mb2.mods[i].start, g_mb2.mods[i].end - g_mb2.mods[i].start);
    return -1;
}
