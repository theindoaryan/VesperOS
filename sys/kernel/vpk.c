// SPDX-License-Identifier: BSD-3-Clause
#include "vpk.h"
#include "sha256.h"
#include "string.h"
#include "athenalibc.h"

static int k_memcmp_vpk(const void *a, const void *b, size_t n) { const u8 *x = a, *y = b; for (size_t i = 0; i < n; i++) if (x[i] != y[i]) return 1; return 0; }
#define DBDIR "/var/lib/vpkg/db"
static char pkginfo[4096], filesbuf[32768], dbbuf[65536];
static u32 dblen;
static u8 iobuf[4096];

static void seterr(char *err, u32 n, const char *a, const char *b) {
    if (!err || !n) return;
    k_snprintf(err, n, "%s%s%s", a, b ? ": " : "", b ? b : "");
}

// tar
static bool is_zero(const u8 *b) { for (int i = 0; i < 512; i++) if (b[i]) return false; return true; }
static u64 oct(const u8 *p, int n) { u64 v = 0; int i = 0; while (i < n && (p[i] == ' ' || p[i] == 0)) i++; for (; i < n && p[i] >= '0' && p[i] <= '7'; i++) v = (v << 3) | (u64)(p[i] - '0'); return v; }
static bool hdr_ok(const u8 *h) { u32 sum = 0; for (int i = 0; i < 512; i++) sum += (i >= 148 && i < 156) ? ' ' : h[i]; return sum == (u32)oct(h + 148, 8); }
static u32 fieldlen(const u8 *p, u32 max) { u32 n = 0; while (n < max && p[n]) n++; return n; }

typedef struct { char path[256]; char link[101]; u8 type; u32 mode; u64 size; } tent_t;

// reads the entry header at *off, returns 1 entry, 0 end of archive, <0 error
static int tar_next(const vpk_src_t *s, u64 *off, tent_t *e) {
    u8 h[512];
    if (*off + 512 > s->size) return *off == s->size ? 0 : VPK_E_FORMAT;
    if (s->read(s->ctx, *off, h, 512) != 512) return VPK_E_IO;
    if (is_zero(h)) return 0;
    if (!hdr_ok(h)) return VPK_E_FORMAT;
    if (k_strncmp((const char *)h + 257, "ustar", 5) != 0) return VPK_E_FORMAT;
    u32 pl = fieldlen(h + 345, 155), nl = fieldlen(h, 100), o = 0;
    if (pl) { k_memcpy(e->path, h + 345, pl); e->path[pl] = '/'; o = pl + 1; }
    k_memcpy(e->path + o, h, nl); e->path[o + nl] = 0;
    u32 ll = fieldlen(h + 157, 100); k_memcpy(e->link, h + 157, ll); e->link[ll] = 0;
    e->type = h[156] ? h[156] : '0'; e->mode = (u32)oct(h + 100, 8) & 07777; e->size = oct(h + 124, 12);
    *off += 512;
    return 1;
}
static u64 data_end(u64 off, u64 size) { return off + ((size + 511) & ~511ull); }

// paths on the volume
static int safe_path(const char *p) {
    size_t l = k_strlen(p);
    if (l == 0 || l > 240 || p[0] == '/') return VPK_E_PATH;
    for (const char *c = p; *c; ) {
        const char *e = c; while (*e && *e != '/') e++;
        size_t n = (size_t)(e - c);
        if (n == 0 || (n == 1 && c[0] == '.') || (n == 2 && c[0] == '.' && c[1] == '.') || n > MFS_NAME_MAX) return VPK_E_PATH;
        c = *e ? e + 1 : e;
    }
    for (const char *c = p; *c; c++) if ((u8)*c < 32 || *c == ' ') return VPK_E_PATH;
    return 0;
}

static void db_add(const char *line) { u32 l = (u32)k_strlen(line); if (dblen + l + 1 < sizeof dbbuf) { k_memcpy(dbbuf + dblen, line, l); dblen += l; dbbuf[dblen++] = '\n'; dbbuf[dblen] = 0; } }

// mkdir -p for the directory part of `path`
static int ensure_dir(mfs_t *m, const char *path, bool whole, u32 *dir_out, bool record) {
    u32 cur = MFS_ROOT_INO; char acc[260]; acc[0] = 0;
    const char *c = path;
    while (*c) {
        const char *e = c; while (*e && *e != '/') e++;
        bool last = (*e == 0);
        if (last && !whole) break;
        char comp[MFS_NAME_MAX + 1]; size_t n = (size_t)(e - c); k_memcpy(comp, c, n); comp[n] = 0;
        if (acc[0]) k_strcat(acc, "/");
        k_strcat(acc, comp);
        u32 next; int r = mfs_lookup(m, cur, comp, &next);
        if (r == MFS_ENOENT) {
            if ((r = mfs_mkdir(m, cur, comp, 0755, 0, 0, &next))) return VPK_E_IO;
            if (record) { char ln[270]; k_snprintf(ln, sizeof ln, "D %s", acc); db_add(ln); }
        } else if (r) return VPK_E_IO;
        else { mfs_stat_t st; if (mfs_stat(m, next, &st) || (st.mode & MFS_S_IFMT) != MFS_S_IFDIR) return VPK_E_CONFLICT; }
        cur = next; c = *e ? e + 1 : e;
    }
    *dir_out = cur;
    return 0;
}
static const char *basename_of(const char *p) { const char *b = p; for (const char *c = p; *c; c++) if (*c == '/') b = c + 1; return b; }

// find "F|L|D ... path" line for `path` in a .FILES buffer
static bool files_lookup(const char *files, const char *path, char *out, u32 outsz) {
    size_t pl = k_strlen(path);
    for (const char *p = files; *p; ) {
        const char *e = p; while (*e && *e != '\n') e++;
        size_t ll = (size_t)(e - p);
        if (ll >= pl + 2 && k_strncmp(e - pl, path, pl) == 0 && e[-(long)pl - 1] == ' ') {
            if (ll >= outsz) ll = outsz - 1;
            k_memcpy(out, p, ll); out[ll] = 0; return true;
        }
        p = *e ? e + 1 : e;
    }
    return false;
}
static const char *kv(const char *text, const char *key, char *out, u32 n) {
    size_t kl = k_strlen(key); out[0] = 0;
    for (const char *p = text; *p; ) {
        const char *e = p; while (*e && *e != '\n') e++;
        if ((size_t)(e - p) > kl && k_strncmp(p, key, kl) == 0 && p[kl] == '=') {
            size_t l = (size_t)(e - p) - kl - 1; if (l >= n) l = n - 1; k_memcpy(out, p + kl + 1, l); out[l] = 0; return out;
        }
        p = *e ? e + 1 : e;
    }
    return out;
}
static bool name_ok(const char *s) { size_t l = k_strlen(s); if (!l || l > 40) return false; for (size_t i = 0; i < l; i++) { char c = s[i]; if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || (i && (c == '.' || c == '_' || c == '+' || c == '-')))) return false; } return true; }
static bool abi_ok(const char *abi, const char *list) { size_t al = k_strlen(abi); for (const char *p = list; *p; ) { const char *e = p; while (*e && *e != ' ') e++; if ((size_t)(e - p) == al && !k_strncmp(p, abi, al)) return true; p = *e ? e + 1 : e; } return false; }

// db
static int db_path(const char *name, char *out) { k_snprintf(out, 100, DBDIR "/%s", name); return 0; }
static int read_db(mfs_t *m, const char *name, char *buf, u32 cap) {
    char p[100]; u32 ino; db_path(name, p);
    int r = mfs_resolve(m, MFS_ROOT_INO, p, true, &ino);
    if (r) return VPK_E_NOTFOUND;
    r = mfs_read(m, ino, 0, buf, cap - 1);
    if (r < 0) return VPK_E_IO;
    buf[r] = 0; return r;
}
bool vpk_installed(mfs_t *m, const char *name, char *version, u32 vsz) {
    static char b[4096]; if (read_db(m, name, b, sizeof b) < 0) return false;
    if (version) kv(b, "version", version, vsz);
    return true;
}

static int remove_by_db(mfs_t *m, const char *db) {
    const char *dirs[300]; int nd = 0;
    for (const char *p = db; *p; ) {
        const char *e = p; while (*e && *e != '\n') e++;
        if (p[0] == 'D' && p[1] == ' ' && nd < 300) dirs[nd++] = p + 2;
        else if ((p[0] == 'F' || p[0] == 'L') && p[1] == ' ') {
            char line[300]; size_t ll = (size_t)(e - p); if (ll >= sizeof line) ll = sizeof line - 1; k_memcpy(line, p, ll); line[ll] = 0;
            const char *path = line + ll; while (path > line && path[-1] != ' ') path--;     // the path is the last field
            u32 dir; char nm[MFS_NAME_MAX + 1];
            if (mfs_resolve_parent(m, MFS_ROOT_INO, path, &dir, nm) == 0) { int r = mfs_unlink(m, dir, nm); if (r && r != MFS_ENOENT) return VPK_E_IO; }
        }
        p = *e ? e + 1 : e;
    }
    for (int i = nd - 1; i >= 0; i--) {                              // newest directories first, leave non-empty ones
        char path[260]; const char *e = dirs[i]; while (*e && *e != '\n') e++;
        size_t l = (size_t)(e - dirs[i]); if (l >= sizeof path) continue; k_memcpy(path, dirs[i], l); path[l] = 0;
        u32 dir; char nm[MFS_NAME_MAX + 1];
        if (mfs_resolve_parent(m, MFS_ROOT_INO, path, &dir, nm) == 0) { int r = mfs_rmdir(m, dir, nm); if (r && r != MFS_ENOTEMPTY && r != MFS_ENOENT) return VPK_E_IO; }
    }
    return 0;
}

int vpk_remove(mfs_t *m, const char *name, char *err, u32 errsz) {
    static char db[65536];
    int r = read_db(m, name, db, sizeof db);
    if (r < 0) { seterr(err, errsz, "not installed", name); return VPK_E_NOTFOUND; }
    // refuse if another installed package depends on it
    u32 ck = 0; char other[48], ov[32];
    while (vpk_list(m, &ck, other, sizeof other, ov, sizeof ov)) {
        if (k_streq(other, name)) continue;
        static char ob[4096]; if (read_db(m, other, ob, sizeof ob) < 0) continue;
        char deps[200]; kv(ob, "depend", deps, sizeof deps);
        for (const char *p = deps; *p; ) {
            while (*p == ' ' || *p == ',') p++;
            const char *e = p; while (*e && *e != ' ' && *e != ',') e++;
            if ((size_t)(e - p) == k_strlen(name) && !k_strncmp(p, name, (size_t)(e - p))) { seterr(err, errsz, other, "depends on it"); return VPK_E_DEPENDS; }
            p = e;
        }
    }
    if ((r = remove_by_db(m, db)) < 0) { mfs_abort(m); seterr(err, errsz, "volume error while removing", name); return r; }
    u32 dir; char nm[MFS_NAME_MAX + 1]; char p[100]; db_path(name, p);
    if (mfs_resolve_parent(m, MFS_ROOT_INO, p, &dir, nm) == 0) mfs_unlink(m, dir, nm);
    return mfs_commit(m) ? VPK_E_IO : 0;
}

int vpk_list(mfs_t *m, u32 *cookie, char *name, u32 namesz, char *version, u32 versz) {
    u32 dir; mfs_dirent_t e;
    if (mfs_resolve(m, MFS_ROOT_INO, DBDIR, true, &dir)) return 0;
    for (;;) {
        int r = mfs_readdir(m, dir, cookie, &e);
        if (r <= 0) return 0;
        if (k_streq(e.name, ".") || k_streq(e.name, "..")) continue;
        k_snprintf(name, namesz, "%s", e.name);
        version[0] = 0; vpk_installed(m, e.name, version, versz);
        return 1;
    }
}

int vpk_verify(mfs_t *m, const char *name, int *nbad, char *err, u32 errsz) {
    static char db[65536];
    int r = read_db(m, name, db, sizeof db);
    if (r < 0) { seterr(err, errsz, "not installed", name); return VPK_E_NOTFOUND; }
    *nbad = 0;
    for (const char *p = db; *p; ) {
        const char *e = p; while (*e && *e != '\n') e++;
        if (p[0] == 'F' && p[1] == ' ') {
            char line[400]; size_t ll = (size_t)(e - p); if (ll >= sizeof line) ll = sizeof line - 1; k_memcpy(line, p, ll); line[ll] = 0;
            char *sha = line + 2, *sp1 = sha; while (*sp1 && *sp1 != ' ') sp1++; *sp1 = 0;
            char *mode = sp1 + 1, *sp2 = mode; while (*sp2 && *sp2 != ' ') sp2++; *sp2 = 0;
            char *size = sp2 + 1, *sp3 = size; while (*sp3 && *sp3 != ' ') sp3++; *sp3 = 0;
            char *path = sp3 + 1;
            u32 ino; sha256_t c; u8 d[32]; char hx[65]; sha256_init(&c); bool bad = false;
            if (mfs_resolve(m, MFS_ROOT_INO, path, false, &ino)) bad = true;
            else { u64 off = 0; int n; while ((n = mfs_read(m, ino, off, iobuf, sizeof iobuf)) > 0) { sha256_update(&c, iobuf, (u32)n); off += (u64)n; } if (n < 0) bad = true; }
            if (!bad) { sha256_final(&c, d); sha256_hex(d, hx); if (!k_streq(hx, sha)) bad = true; }
            if (bad) { if (*nbad == 0) seterr(err, errsz, "modified or missing", path); (*nbad)++; }
        }
        p = *e ? e + 1 : e;
    }
    return 0;
}

// install
static int fail(mfs_t *m, int code, char *err, u32 errsz, const char *a, const char *b) { mfs_abort(m); seterr(err, errsz, a, b); return code; }

int vpk_install(mfs_t *m, const vpk_src_t *src, const u8 *expect, const vpk_sys_t *sys, vpk_info_t *info, char *err, u32 errsz) {
    if (err && errsz) err[0] = 0;
    if (expect) {                                                      // 1. the whole file against the (trusted) index hash
        sha256_t c; u8 d[32]; sha256_init(&c);
        for (u64 off = 0; off < src->size; ) { u32 n = src->size - off > sizeof iobuf ? (u32)sizeof iobuf : (u32)(src->size - off); if (src->read(src->ctx, off, iobuf, n) != (int)n) { seterr(err, errsz, "read error", NULL); return VPK_E_IO; } sha256_update(&c, iobuf, n); off += n; }
        sha256_final(&c, d);
        if (k_memcmp_vpk(d, expect, 32)) { char hx[65]; sha256_hex(d, hx); seterr(err, errsz, "package SHA-256 does not match the index; got", hx); return VPK_E_SHA; }
    }
    u64 off = 0; tent_t e; int r;
    // 2. metadata: .PKGINFO then .FILES, both before any payload
    if ((r = tar_next(src, &off, &e)) != 1 || !k_streq(e.path, ".PKGINFO") || e.size >= sizeof pkginfo) { seterr(err, errsz, "first entry must be .PKGINFO", NULL); return VPK_E_FORMAT; }
    if (src->read(src->ctx, off, pkginfo, (u32)e.size) != (int)e.size) return VPK_E_IO;
    pkginfo[e.size] = 0; off = data_end(off, e.size);
    if ((r = tar_next(src, &off, &e)) != 1 || !k_streq(e.path, ".FILES") || e.size >= sizeof filesbuf) { seterr(err, errsz, "second entry must be .FILES (and fit 32 KiB)", NULL); return VPK_E_FORMAT; }
    if (src->read(src->ctx, off, filesbuf, (u32)e.size) != (int)e.size) return VPK_E_IO;
    filesbuf[e.size] = 0; off = data_end(off, e.size);
    vpk_info_t in; k_memset(&in, 0, sizeof in);
    kv(pkginfo, "pkgname", in.name, sizeof in.name); kv(pkginfo, "pkgver", in.version, sizeof in.version); kv(pkginfo, "arch", in.arch, sizeof in.arch);
    kv(pkginfo, "abi", in.abi, sizeof in.abi); kv(pkginfo, "depend", in.depend, sizeof in.depend); kv(pkginfo, "desc", in.desc, sizeof in.desc);
    if (!name_ok(in.name) || !in.version[0]) { seterr(err, errsz, "bad package name or version", in.name); return VPK_E_FORMAT; }
    if (!k_streq(in.arch, sys->arch) || !abi_ok(in.abi, sys->abi_accept)) { char t[80]; k_snprintf(t, sizeof t, "%s/%s on a %s system", in.arch, in.abi, sys->arch); seterr(err, errsz, "package is for a different system", t); return VPK_E_ARCH; }
    if (info) *info = in;

    // 3. upgrade: take the old version out first (same uncommitted transaction, a failure below restores it)
    static char olddb[65536];
    if (read_db(m, in.name, olddb, sizeof olddb) >= 0 && remove_by_db(m, olddb) < 0) return fail(m, VPK_E_IO, err, errsz, "could not remove the old version", in.name);
    dblen = 0; dbbuf[0] = 0;
    { char l[200]; k_snprintf(l, sizeof l, "name=%s", in.name); db_add(l); k_snprintf(l, sizeof l, "version=%s", in.version); db_add(l);
      k_snprintf(l, sizeof l, "arch=%s", in.arch); db_add(l); k_snprintf(l, sizeof l, "abi=%s", in.abi); db_add(l); k_snprintf(l, sizeof l, "depend=%s", in.depend); db_add(l); }

    // 4. payload
    u32 nfiles = 0; u64 bytes = 0;
    while ((r = tar_next(src, &off, &e)) == 1) {
        size_t pl = k_strlen(e.path); while (pl > 1 && e.path[pl - 1] == '/') e.path[--pl] = 0;       // tar writes "dir/"
        u64 body = off; off = data_end(off, e.size);
        if ((r = safe_path(e.path))) return fail(m, r, err, errsz, "unsafe path in package", e.path);
        char meta[300];
        if (!files_lookup(filesbuf, e.path, meta, sizeof meta)) return fail(m, VPK_E_FORMAT, err, errsz, "entry is not listed in .FILES", e.path);
        u32 dir; char nm[MFS_NAME_MAX + 1];
        if (e.type == '5') {                                           // directory
            if (ensure_dir(m, e.path, true, &dir, true)) return fail(m, VPK_E_CONFLICT, err, errsz, "directory conflicts with a file", e.path);
        } else if (e.type == '2' || e.type == '0' || e.type == '1') {
            if ((r = ensure_dir(m, e.path, false, &dir, true))) return fail(m, r, err, errsz, "parent directory problem", e.path);
            k_snprintf(nm, sizeof nm, "%s", basename_of(e.path));
            u32 existing; int er = mfs_lookup(m, dir, nm, &existing);
            if (er == 0) return fail(m, VPK_E_CONFLICT, err, errsz, "file already exists (owned by another package or by you)", e.path);
            if (er != MFS_ENOENT) return fail(m, VPK_E_IO, err, errsz, "volume error", e.path);
            if (e.type == '2') {
                if (mfs_symlink(m, dir, nm, e.link, 0, 0, NULL)) return fail(m, VPK_E_IO, err, errsz, "cannot create symlink", e.path);
                char l[400]; k_snprintf(l, sizeof l, "L %s %s", e.link, e.path); db_add(l);
            } else if (e.type == '1') {
                u32 target; if (safe_path(e.link) || mfs_resolve(m, MFS_ROOT_INO, e.link, false, &target) || mfs_link(m, dir, nm, target)) return fail(m, VPK_E_IO, err, errsz, "cannot create hard link", e.path);
            } else {
                u32 ino; if (mfs_create(m, dir, nm, e.mode, 0, 0, &ino)) return fail(m, VPK_E_IO, err, errsz, "cannot create file", e.path);
                sha256_t c; u8 d[32]; char hx[65]; sha256_init(&c);
                for (u64 done = 0; done < e.size; ) {
                    u32 n = e.size - done > sizeof iobuf ? (u32)sizeof iobuf : (u32)(e.size - done);
                    if (src->read(src->ctx, body + done, iobuf, n) != (int)n) return fail(m, VPK_E_IO, err, errsz, "read error in", e.path);
                    sha256_update(&c, iobuf, n);
                    if (mfs_write(m, ino, done, iobuf, n) != (int)n) return fail(m, VPK_E_IO, err, errsz, "cannot write (volume full?)", e.path);
                    done += n;
                }
                sha256_final(&c, d); sha256_hex(d, hx);
                char want[65]; { const char *p = meta + 2; u32 i = 0; while (*p && *p != ' ' && i < 64) want[i++] = *p++; want[i] = 0; }
                if (!k_streq(hx, want)) return fail(m, VPK_E_FILESHA, err, errsz, "content does not match its hash", e.path);
                char l[400]; k_snprintf(l, sizeof l, "F %s %o %u %s", hx, e.mode, (u32)e.size, e.path); db_add(l);
                bytes += e.size;
            }
            nfiles++;
        } else return fail(m, VPK_E_UNSUP, err, errsz, "unsupported tar entry type in", e.path);
    }
    if (r < 0) return fail(m, r, err, errsz, r == VPK_E_FORMAT ? "damaged or truncated archive" : "read error", NULL);
    // 5. every listed file must have been present
    for (const char *p = filesbuf; *p; ) {
        const char *ee = p; while (*ee && *ee != '\n') ee++;
        if ((p[0] == 'F' || p[0] == 'L') && p[1] == ' ') {
            char path[260]; const char *q = ee; while (q > p && q[-1] != ' ') q--; size_t l = (size_t)(ee - q); if (l >= sizeof path) l = sizeof path - 1; k_memcpy(path, q, l); path[l] = 0;
            u32 t; if (mfs_resolve(m, MFS_ROOT_INO, path, false, &t)) return fail(m, VPK_E_FORMAT, err, errsz, "listed in .FILES but missing from the archive", path);
        }
        p = *ee ? ee + 1 : ee;
    }
    // 6. record and commit
    u32 dbdir, ino; char p[100]; db_path(in.name, p); char nm[MFS_NAME_MAX + 1];
    if (mfs_resolve_parent(m, MFS_ROOT_INO, p, &dbdir, nm) == 0) mfs_unlink(m, dbdir, nm);              // an upgrade replaces the old entry
    if (mfs_resolve_parent(m, MFS_ROOT_INO, p, &dbdir, nm) || mfs_create(m, dbdir, nm, 0644, 0, 0, &ino)) return fail(m, VPK_E_IO, err, errsz, "cannot create the package database entry", in.name);
    for (u32 o = 0; o < dblen; ) { u32 n = dblen - o > 4096 ? 4096 : dblen - o; if (mfs_write(m, ino, o, dbbuf + o, n) != (int)n) return fail(m, VPK_E_IO, err, errsz, "cannot write the package database", in.name); o += n; }
    if (mfs_commit(m)) return fail(m, VPK_E_IO, err, errsz, "commit failed", NULL);
    in.nfiles = nfiles; in.bytes = bytes; if (info) *info = in;
    return 0;
}

// index
static void word(const char **pp, char *out, u32 n) { const char *p = *pp; while (*p == ' ') p++; u32 i = 0; while (*p && *p != ' ' && *p != '\n') { if (i + 1 < n) out[i++] = *p; p++; } out[i] = 0; *pp = p; }
bool vpk_index_find(const char *index, const char *name, vpk_ient_t *o) {
    bool found = false; k_memset(o, 0, sizeof *o);
    for (const char *p = index; *p; ) {
        const char *e = p; while (*e && *e != '\n') e++;
        if (p[1] == ' ') {
            const char *q = p + 2; char w[48]; word(&q, w, sizeof w);
            if (k_streq(w, name)) {
                if (p[0] == 'P' && !found) {
                    k_strcpy(o->name, w); word(&q, o->version, sizeof o->version); word(&q, o->arch, sizeof o->arch); word(&q, o->abi, sizeof o->abi);
                    char sz[16]; word(&q, sz, sizeof sz); u32 v = 0; for (char *c = sz; *c >= '0' && *c <= '9'; c++) v = v * 10 + (u32)(*c - '0'); o->size = v;
                    word(&q, o->sha, sizeof o->sha); word(&q, o->file, sizeof o->file); found = true;
                } else if (p[0] == 'R') { size_t l = (size_t)(e - q); while (l && *q == ' ') { q++; l--; } if (l >= sizeof o->deps) l = sizeof o->deps - 1; k_memcpy(o->deps, q, l); o->deps[l] = 0; }
                else if (p[0] == 'D') { size_t l = (size_t)(e - q); while (l && *q == ' ') { q++; l--; } if (l >= sizeof o->desc) l = sizeof o->desc - 1; k_memcpy(o->desc, q, l); o->desc[l] = 0; }
            }
        }
        p = *e ? e + 1 : e;
    }
    return found;
}

static int plan_rec(mfs_t *m, const char *index, const char *name, char order[][48], int *n, int max, int depth, char *missing, u32 missz) {
    if (depth > 8) return VPK_E_FORMAT;
    for (int i = 0; i < *n; i++) if (k_streq(order[i], name)) return 0;
    if (vpk_installed(m, name, NULL, 0)) return 0;
    vpk_ient_t ie;
    if (!vpk_index_find(index, name, &ie)) { if (missing) k_snprintf(missing, missz, "%s", name); return VPK_E_NOTFOUND; }
    for (const char *p = ie.deps; *p; ) {
        while (*p == ' ' || *p == ',') p++;
        if (!*p) break;
        char d[48]; u32 i = 0; while (*p && *p != ' ' && *p != ',' && i + 1 < sizeof d) d[i++] = *p++; d[i] = 0;
        int r = plan_rec(m, index, d, order, n, max, depth + 1, missing, missz);
        if (r) return r;
    }
    if (*n >= max) return VPK_E_FORMAT;
    k_snprintf(order[(*n)++], 48, "%s", name);
    return 0;
}
int vpk_plan(mfs_t *m, const char *index, const char *name, char order[][48], int max, char *missing, u32 missz) {
    int n = 0; int r = plan_rec(m, index, name, order, &n, max, 0, missing, missz);
    return r ? r : n;
}

// snapshots
int vpk_auto_snapshot(mfs_t *m) {
    int keep = 6, cnt = 0; char oldest[32] = ""; u64 otx = ~0ull;
    for (int i = 0; i < mfs_snapshot_count(m); i++) { const mfs_snap_t *s = mfs_snapshot_at(m, i); if (!k_strncmp(s->name, "vpkg-auto-", 10)) { cnt++; if (s->txg < otx) { otx = s->txg; k_snprintf(oldest, sizeof oldest, "%s", s->name); } } }
    if (cnt >= keep && oldest[0]) mfs_snapshot_delete(m, oldest);
    char nm[32]; k_snprintf(nm, sizeof nm, "vpkg-auto-%u", (u32)m->cur_txg);
    return mfs_snapshot(m, nm);
}
int vpk_rollback(mfs_t *m, char *snapname, u32 n) {
    u64 best = 0; char name[32] = "";
    for (int i = 0; i < mfs_snapshot_count(m); i++) { const mfs_snap_t *s = mfs_snapshot_at(m, i); if (!k_strncmp(s->name, "vpkg-auto-", 10) && s->txg >= best) { best = s->txg; k_snprintf(name, sizeof name, "%s", s->name); } }
    if (!name[0]) return VPK_E_NOTFOUND;
    if (snapname) k_snprintf(snapname, n, "%s", name);
    return mfs_snapshot_rollback(m, name) ? VPK_E_IO : 0;
}
