// SPDX-License-Identifier: BSD-3-Clause
// the storage_exists/touch/remove/list part of kernel/storage_mount.c, straight on the test's MFS volume V (host tests only)
bool storage_exists(const char *path) { u32 ino; return mfs_resolve(&V, 1, path, true, &ino) == 0; }
static int mkp(const char *path) {                                  // parents of path
    char tmp[160]; size_t n = strlen(path); if (n >= sizeof tmp) return -1; memcpy(tmp, path, n + 1);
    u32 dir = 1;
    for (char *p = tmp + 1; *p; p++) if (*p == '/') {
        *p = 0; char *name = strrchr(tmp, '/') + 1; u32 ino;
        int r = mfs_lookup(&V, dir, name, &ino);
        if (r == MFS_ENOENT) r = mfs_mkdir(&V, dir, name, 0755, 0, 0, &ino);
        if (r) return r;
        dir = ino; *p = '/';
    }
    return 0;
}
int storage_touch(const char *path) {
    u32 dir, ino; char name[MFS_NAME_MAX + 1];
    if (mkp(path)) return -1;
    int r = mfs_resolve_parent(&V, 1, path, &dir, name); if (r) return r;
    r = mfs_lookup(&V, dir, name, &ino); if (r == 0) return 0; if (r != MFS_ENOENT) return r;
    if ((r = mfs_create(&V, dir, name, 0644, 0, 0, &ino))) return r;
    return mfs_commit(&V);
}
int storage_remove(const char *path) {
    u32 dir, ino; char name[MFS_NAME_MAX + 1];
    int r = mfs_resolve_parent(&V, 1, path, &dir, name); if (r) return r == MFS_ENOENT ? 1 : r;
    r = mfs_lookup(&V, dir, name, &ino); if (r == MFS_ENOENT) return 1; if (r) return r;
    if ((r = mfs_unlink(&V, dir, name))) return r;
    return mfs_commit(&V) < 0 ? -1 : 0;
}
int storage_list(const char *path, void (*cb)(const char *name, void *arg), void *arg) {
    u32 dir, ck = 0; mfs_dirent_t e; int n = 0;
    if (mfs_resolve(&V, 1, path, true, &dir)) return -1;
    while (mfs_readdir(&V, dir, &ck, &e) > 0) { if (!strcmp(e.name, ".") || !strcmp(e.name, "..")) continue; cb(e.name, arg); n++; }
    return n;
}
