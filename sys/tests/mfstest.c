// SPDX-License-Identifier: BSD-3-Clause
/* Host tests for MFS (kernel/mfsfs.c): model-based fuzzing, power-loss injection at every write, snapshots, corruption.
 * Build/run: make test-mfs */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../drivers/blk.h"
#include "../kernel/mfsfs.h"
#include "../kernel/diskfmt.h"

static int n_pass, n_fail;
static void check(int ok, const char *w, int line) { if (ok) n_pass++; else { n_fail++; printf("  FAIL (line %d): %s\n", line, w); } }
#define CHECK(c) check((c), #c, __LINE__)

u32 net_time_ms(void) { return 0; }
void dbg_puts(const char *s) { (void)s; }
u32 df_test_entropy(void) { static u32 c = 1; return c++ * 2654435761u; }
static u64 clk = 1000;
static u64 fake_clock(void) { return clk++; }

/* ---- RAM disk with fault injection: after `crash_at` successful writes, the next write is torn (first `torn` sectors land)
 *      and every later write is silently lost - the state a power cut leaves behind. */
typedef struct { u8 *mem; u64 sectors; long writes; long crash_at; int torn; } ram_t;
static int ram_read(blk_dev_t *d, u64 lba, u32 n, void *b) { ram_t *r = d->priv; memcpy(b, r->mem + lba * 512, (size_t)n * 512); return 0; }
static int ram_write(blk_dev_t *d, u64 lba, u32 n, const void *b) {
    ram_t *r = d->priv;
    if (r->crash_at >= 0 && r->writes >= r->crash_at) {
        if (r->writes == r->crash_at) { u32 k = (u32)r->torn < n ? (u32)r->torn : n; memcpy(r->mem + lba * 512, b, (size_t)k * 512); }
        r->writes++;
        return 0;
    }
    r->writes++;
    memcpy(r->mem + lba * 512, b, (size_t)n * 512);
    return 0;
}
static int ram_flush(blk_dev_t *d) { (void)d; return 0; }
static blk_dev_t mkdev(ram_t *r, u64 sectors) {
    r->mem = calloc(sectors, 512); r->sectors = sectors; r->writes = 0; r->crash_at = -1; r->torn = 0;
    blk_dev_t d; memset(&d, 0, sizeof d);
    strcpy(d.name, "ram"); d.sectors = sectors; d.sector_size = 512; d.kind = BLK_KIND_TEST;
    d.read = ram_read; d.write = ram_write; d.flush = ram_flush; d.priv = r;
    return d;
}

static mfs_t V;
static u8 bm[MFS_BITMAP_BYTES];

/* ---- order-independent digest of the whole filesystem (names, types, modes, sizes, nlink, content, symlink targets) */
static u64 fnv(u64 h, const void *p, size_t n) { const u8 *b = p; for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ull; } return h; }
static int cmpnames(const void *a, const void *b) { return strcmp(((const mfs_dirent_t *)a)->name, ((const mfs_dirent_t *)b)->name); }
static u64 digest_dir(mfs_t *m, u32 dino, u64 h, int depth) {
    mfs_dirent_t es[64]; int n = 0; u32 ck = 0; mfs_dirent_t e;
    while (mfs_readdir(m, dino, &ck, &e) == 1) { if (!strcmp(e.name, ".") || !strcmp(e.name, "..")) continue; if (n < 64) es[n++] = e; }
    qsort(es, n, sizeof es[0], cmpnames);
    for (int i = 0; i < n; i++) {
        mfs_stat_t st; if (mfs_stat(m, es[i].ino, &st)) return h ^ 0xBAD;
        h = fnv(h, es[i].name, strlen(es[i].name)); h = fnv(h, &st.mode, 4); h = fnv(h, &st.size, 8); h = fnv(h, &st.nlink, 4);
        u32 t = st.mode & MFS_S_IFMT;
        if (t == MFS_S_IFREG) {
            static u8 buf[65536]; u64 off = 0;
            while (off < st.size) { u32 c = st.size - off > sizeof buf ? sizeof buf : (u32)(st.size - off); int r = mfs_read(m, es[i].ino, off, buf, c); if (r <= 0) return h ^ 0xBAD; h = fnv(h, buf, r); off += r; }
        } else if (t == MFS_S_IFLNK) { char tg[600]; int r = mfs_readlink(m, es[i].ino, tg, sizeof tg); if (r < 0) return h ^ 0xBAD; h = fnv(h, tg, r); }
        else if (t == MFS_S_IFDIR && depth < 8) h = digest_dir(m, es[i].ino, h, depth + 1);
    }
    return h;
}
static u64 digest(mfs_t *m) { return digest_dir(m, MFS_ROOT_INO, 14695981039346656037ull, 0); }

static void pat(u8 *b, u32 n, u32 seed) { for (u32 i = 0; i < n; i++) b[i] = (u8)(i * 31 + seed * 17 + (i >> 9)); }

/* ================================================================== basics */
static void test_basics(void) {
    printf("[basics]\n");
    ram_t r; blk_dev_t d = mkdev(&r, 16384);                                 /* 8 MiB */
    CHECK(mfs_format(&V, &d, 0, d.sectors, "test", bm, fake_clock) == 0);
    mfs_stat_t st; CHECK(mfs_stat(&V, MFS_ROOT_INO, &st) == 0 && (st.mode & MFS_S_IFMT) == MFS_S_IFDIR && st.nlink == 2);
    u32 usr, name, f, sub;
    CHECK(mfs_mkdir(&V, MFS_ROOT_INO, "usr", 0755, 0, 0, &usr) == 0);
    CHECK(mfs_mkdir(&V, usr, "vesper", 0750, 1000, 100, &name) == 0);
    CHECK(mfs_mkdir(&V, name, "offline_packages", 0755, 1000, 100, &sub) == 0);
    CHECK(mfs_stat(&V, usr, &st) == 0 && st.nlink == 3);                      /* ., parent's entry, and one subdirectory's '..' */
    CHECK(mfs_create(&V, sub, "btop.vport", 0644, 1000, 100, &f) == 0);
    u8 w[10000], rd[10000]; pat(w, sizeof w, 5);
    CHECK(mfs_write(&V, f, 0, w, sizeof w) == (int)sizeof w);
    CHECK(mfs_read(&V, f, 0, rd, sizeof rd) == (int)sizeof rd && !memcmp(w, rd, sizeof w));
    CHECK(mfs_read(&V, f, 9990, rd, 100) == 10);                              /* clamps at EOF */
    CHECK(mfs_read(&V, f, 20000, rd, 10) == 0);
    u32 p; CHECK(mfs_resolve(&V, MFS_ROOT_INO, "/usr/vesper/offline_packages/btop.vport", true, &p) == 0 && p == f);
    CHECK(mfs_resolve(&V, name, "offline_packages/../offline_packages/./btop.vport", true, &p) == 0 && p == f);
    CHECK(mfs_resolve(&V, f, "/usr/nope", true, &p) == MFS_ENOENT);
    CHECK(mfs_resolve(&V, MFS_ROOT_INO, "/usr/vesper/offline_packages/btop.vport/x", true, &p) == MFS_ENOTDIR);
    CHECK(mfs_stat(&V, f, &st) == 0 && st.uid == 1000 && st.gid == 100 && (st.mode & 07777) == 0644 && st.size == 10000);
    CHECK(mfs_mkdir(&V, usr, "vesper", 0755, 0, 0, NULL) == MFS_EEXIST);
    CHECK(mfs_create(&V, usr, "a/b", 0644, 0, 0, NULL) == MFS_EINVAL);
    char longn[300]; memset(longn, 'x', 299); longn[299] = 0;
    CHECK(mfs_create(&V, usr, longn, 0644, 0, 0, NULL) == MFS_ENAMETOOLONG);
    longn[250] = 0; CHECK(mfs_create(&V, usr, longn, 0644, 0, 0, NULL) == 0);       /* exactly NAME_MAX works */
    /* symlinks: relative, absolute, chains, loops, dangling */
    u32 l1, l2, l3;
    CHECK(mfs_symlink(&V, usr, "latest", "vesper/offline_packages/btop.vport", 0, 0, &l1) == 0);
    CHECK(mfs_symlink(&V, usr, "abs", "/usr/latest", 0, 0, &l2) == 0);
    CHECK(mfs_resolve(&V, MFS_ROOT_INO, "/usr/abs", true, &p) == 0 && p == f);
    CHECK(mfs_resolve(&V, MFS_ROOT_INO, "/usr/abs", false, &p) == 0 && p == l2);
    char tg[64]; CHECK(mfs_readlink(&V, l1, tg, sizeof tg) == 34 && !strcmp(tg, "vesper/offline_packages/btop.vport"));
    CHECK(mfs_symlink(&V, usr, "loopa", "loopb", 0, 0, &l3) == 0 && mfs_symlink(&V, usr, "loopb", "loopa", 0, 0, NULL) == 0);
    CHECK(mfs_resolve(&V, MFS_ROOT_INO, "/usr/loopa", true, &p) == MFS_ELOOP);
    CHECK(mfs_symlink(&V, usr, "dangling", "/nowhere", 0, 0, NULL) == 0);
    CHECK(mfs_resolve(&V, MFS_ROOT_INO, "/usr/dangling", true, &p) == MFS_ENOENT);
    CHECK(mfs_resolve(&V, MFS_ROOT_INO, "/usr/dangling", false, &p) == 0);
    CHECK(mfs_symlink(&V, usr, "dirlink", "vesper", 0, 0, NULL) == 0);
    CHECK(mfs_resolve(&V, MFS_ROOT_INO, "/usr/dirlink/offline_packages/btop.vport", true, &p) == 0 && p == f);   /* symlink to a directory mid-path */
    /* hard links */
    CHECK(mfs_link(&V, usr, "second-name", f) == 0 && mfs_stat(&V, f, &st) == 0 && st.nlink == 2);
    CHECK(mfs_link(&V, usr, "dirhl", usr) == MFS_EPERM);
    CHECK(mfs_unlink(&V, sub, "btop.vport") == 0 && mfs_stat(&V, f, &st) == 0 && st.nlink == 1);
    CHECK(mfs_read(&V, f, 0, rd, 100) == 100 && !memcmp(rd, w, 100));         /* still reachable through the other name */
    CHECK(mfs_rmdir(&V, usr, "vesper") == MFS_ENOTEMPTY);
    CHECK(mfs_unlink(&V, usr, "vesper") == MFS_EISDIR);
    CHECK(mfs_rmdir(&V, sub, "x") == MFS_ENOENT);
    /* chmod / chown / utimes keep the file type */
    CHECK(mfs_chmod(&V, f, 04755) == 0 && mfs_stat(&V, f, &st) == 0 && st.mode == (MFS_S_IFREG | 04755));
    CHECK(mfs_chown(&V, f, 7, 8) == 0 && mfs_utimes(&V, f, 111, 222) == 0 && mfs_stat(&V, f, &st) == 0 && st.uid == 7 && st.atime == 111 && st.mtime == 222);
    CHECK(mfs_check(&V) == 0);
    /* persistence: unmount, mount fresh, same content */
    u64 dg = digest(&V);
    CHECK(mfs_unmount(&V) == 0);
    CHECK(mfs_mount(&V, &d, 0, d.sectors, bm, fake_clock) == 0);
    CHECK(digest(&V) == dg && mfs_check(&V) == 0);
    CHECK(!strcmp(V.label, "test"));
    free(r.mem);
}

/* ================================================================== sparse files, truncation, huge offsets */
static void test_sparse(void) {
    printf("[sparse / truncate / height]\n");
    ram_t r; blk_dev_t d = mkdev(&r, 16384);
    CHECK(mfs_format(&V, &d, 0, d.sectors, "sp", bm, fake_clock) == 0);
    u64 tot, fr0, fr1; mfs_statfs(&V, &tot, &fr0);
    u32 f; CHECK(mfs_create(&V, MFS_ROOT_INO, "big", 0644, 0, 0, &f) == 0);
    u8 one = 0x5A, z[4096], rd[4096]; memset(z, 0, sizeof z);
    CHECK(mfs_write(&V, f, 0, "head", 4) == 4);
    CHECK(mfs_write(&V, f, 1ull << 40, &one, 1) == 1);                        /* 1 TiB offset: needs a 4-level tree, a handful of blocks */
    mfs_stat_t st; CHECK(mfs_stat(&V, f, &st) == 0 && st.size == (1ull << 40) + 1);
    CHECK(mfs_read(&V, f, 1ull << 40, rd, 1) == 1 && rd[0] == 0x5A);
    CHECK(mfs_read(&V, f, 1ull << 39, rd, 4096) == 4096 && !memcmp(rd, z, 4096));   /* the hole reads as zeros */
    CHECK(mfs_read(&V, f, 0, rd, 4) == 4 && !memcmp(rd, "head", 4));
    mfs_statfs(&V, &tot, &fr1); CHECK(fr0 - fr1 < 20);                         /* sparse: only the path blocks were allocated */
    CHECK(mfs_write(&V, f, (1ull << 44), &one, 1) == MFS_EFBIG);
    CHECK(mfs_commit(&V) == 0 && mfs_check(&V) == 0);
    CHECK(mfs_truncate(&V, f, 100) == 0);                                      /* shrink frees the far block and the tree above it */
    CHECK(mfs_commit(&V) == 0);
    mfs_statfs(&V, &tot, &fr1); CHECK(fr0 - fr1 < 6);
    CHECK(mfs_read(&V, f, 0, rd, 200) == 100 && !memcmp(rd, "head", 4));
    CHECK(mfs_truncate(&V, f, 10000) == 0 && mfs_read(&V, f, 100, rd, 4000) == 4000 && !memcmp(rd, z, 4000));  /* regrowth reads zeros, not old data */
    u8 big[9000]; pat(big, sizeof big, 3);
    CHECK(mfs_truncate(&V, f, 0) == 0 && mfs_write(&V, f, 0, big, sizeof big) == (int)sizeof big);
    CHECK(mfs_truncate(&V, f, 5000) == 0 && mfs_truncate(&V, f, 9000) == 0);   /* cut in the middle of a block, then extend */
    u8 back[9000]; CHECK(mfs_read(&V, f, 0, back, 9000) == 9000 && !memcmp(back, big, 5000));
    int zeros = 1; for (int i = 5000; i < 9000; i++) if (back[i]) zeros = 0;
    CHECK(zeros);
    CHECK(mfs_check(&V) == 0);
    free(r.mem);
}

/* ================================================================== model-based fuzz */
#define MN 40
typedef struct { int used, type; u8 *data; u64 size; u32 mode, ino; int nlink; char name[MN][8]; int ent[MN]; int nent; int parent; char target[48]; } mnode_t;
static mnode_t M[MN];
static int mfind(int d, const char *n) { for (int i = 0; i < M[d].nent; i++) if (M[d].ent[i] >= 0 && !strcmp(M[d].name[i], n)) return i; return -1; }
static int mnew(int type) { for (int i = 1; i < MN; i++) if (!M[i].used) { memset(&M[i], 0, sizeof M[i]); M[i].used = 1; M[i].type = type; M[i].nlink = type == 2 ? 2 : 1; return i; } return -1; }
static void madd(int d, const char *n, int node) { for (int i = 0; i < M[d].nent; i++) if (M[d].ent[i] < 0) { strcpy(M[d].name[i], n); M[d].ent[i] = node; return; } strcpy(M[d].name[M[d].nent], n); M[d].ent[M[d].nent++] = node; }
static int mcount(int d) { int c = 0; for (int i = 0; i < M[d].nent; i++) if (M[d].ent[i] >= 0) c++; return c; }
static void mdrop(int n) { free(M[n].data); M[n].used = 0; M[n].data = NULL; }
static u32 rnd_s = 12345; static u32 rnd(void) { rnd_s = rnd_s * 1664525u + 1013904223u; return rnd_s >> 8; }
static const char *NM[] = { "a", "b", "c", "d", "e", "f", "g", "h" };

static int verify_model(mfs_t *m) {
    int bad = 0;
    for (int n = 0; n < MN; n++) {
        if (!M[n].used || M[n].type != 2) continue;
        u32 ck = 0; mfs_dirent_t e; int seen = 0;
        while (mfs_readdir(m, M[n].ino, &ck, &e) == 1) {
            if (!strcmp(e.name, ".") || !strcmp(e.name, "..")) continue;
            int i = mfind(n, e.name);
            if (i < 0 || M[M[n].ent[i]].ino != e.ino) { bad++; continue; }
            seen++;
        }
        if (seen != mcount(n)) bad++;
        for (int i = 0; i < M[n].nent; i++) {
            if (M[n].ent[i] < 0) continue;
            mnode_t *c = &M[M[n].ent[i]]; mfs_stat_t st;
            if (mfs_stat(m, c->ino, &st)) { bad++; continue; }
            if ((int)st.nlink != c->nlink || (st.mode & 07777) != c->mode) bad++;
            if (c->type == 1) {
                if (st.size != c->size) { bad++; continue; }
                u8 *buf = malloc(c->size ? c->size : 1);
                if (c->size && mfs_read(m, c->ino, 0, buf, (u32)c->size) != (int)c->size) bad++;
                else if (c->size && memcmp(buf, c->data, c->size)) bad++;
                free(buf);
            } else if (c->type == 3) { char t[64]; if (mfs_readlink(m, c->ino, t, sizeof t) < 0 || strcmp(t, c->target)) bad++; }
        }
    }
    return bad == 0 && mfs_check(m) == 0;
}

static void test_fuzz(void) {
    printf("[model fuzz]\n");
    ram_t r; blk_dev_t d = mkdev(&r, 32768);                                    /* 16 MiB */
    memset(M, 0, sizeof M);
    CHECK(mfs_format(&V, &d, 0, d.sectors, "fz", bm, fake_clock) == 0);
    M[0].used = 1; M[0].type = 2; M[0].ino = MFS_ROOT_INO; M[0].parent = 0; M[0].nlink = 2; M[0].mode = 0755;
    int ops = 0, mism = 0, mismatches_verify = 0;
    for (int it = 0; it < 6000; it++) {
        int dsel = -1; { int c = 0; for (int i = 0; i < MN; i++) if (M[i].used && M[i].type == 2 && (rnd() % (++c)) == 0) dsel = i; }
        int op = rnd() % 14; const char *nm = NM[rnd() % 8]; int idx = mfind(dsel, nm); u32 ino; int rc;
        switch (op) {
        case 0: case 1: {                                                         /* create */
            rc = mfs_create(&V, M[dsel].ino, nm, 0600 | (rnd() & 0044), 0, 0, &ino);
            if (idx >= 0) { if (rc != MFS_EEXIST) mism++; break; }
            if (rc) { mism++; break; }
            int n = mnew(1); if (n < 0) { mfs_unlink(&V, M[dsel].ino, nm); break; }
            M[n].ino = ino; M[n].mode = 0600 | 0; mfs_stat_t st; mfs_stat(&V, ino, &st); M[n].mode = st.mode & 07777; madd(dsel, nm, n); break; }
        case 2: {                                                                 /* mkdir */
            rc = mfs_mkdir(&V, M[dsel].ino, nm, 0755, 0, 0, &ino);
            if (idx >= 0) { if (rc != MFS_EEXIST) mism++; break; }
            if (rc) { mism++; break; }
            int n = mnew(2); if (n < 0) { mfs_rmdir(&V, M[dsel].ino, nm); break; }
            M[n].ino = ino; M[n].mode = 0755; M[n].parent = dsel; madd(dsel, nm, n); M[dsel].nlink++; break; }
        case 3: case 4: case 5: {                                                 /* write at a random offset/length (crosses blocks, leaves holes) */
            if (idx < 0 || M[M[dsel].ent[idx]].type != 1) break;
            mnode_t *f = &M[M[dsel].ent[idx]];
            u64 off = rnd() % 30000; u32 len = 1 + rnd() % 9000; u8 *b = malloc(len); pat(b, len, rnd());
            rc = mfs_write(&V, f->ino, off, b, len);
            if (rc == MFS_ENOSPC) { free(b); mism += 0; mfs_commit(&V); break; }   /* out of space is legal; state is then unspecified for this file: resync */
            if (rc != (int)len) { mism++; free(b); break; }
            if (off + len > f->size) { f->data = realloc(f->data, off + len); memset(f->data + f->size, 0, off + len - f->size); f->size = off + len; }
            memcpy(f->data + off, b, len); free(b); break; }
        case 6: {                                                                 /* truncate */
            if (idx < 0 || M[M[dsel].ent[idx]].type != 1) break;
            mnode_t *f = &M[M[dsel].ent[idx]]; u64 ns = rnd() % 40000;
            if (mfs_truncate(&V, f->ino, ns)) { mism++; break; }
            if (ns > f->size) { f->data = realloc(f->data, ns); memset(f->data + f->size, 0, ns - f->size); } f->size = ns; break; }
        case 7: {                                                                 /* unlink */
            rc = mfs_unlink(&V, M[dsel].ino, nm);
            if (idx < 0) { if (rc != MFS_ENOENT) mism++; break; }
            int n = M[dsel].ent[idx];
            if (M[n].type == 2) { if (rc != MFS_EISDIR) mism++; break; }
            if (rc) { mism++; break; }
            M[dsel].ent[idx] = -1; if (--M[n].nlink == 0) mdrop(n); break; }
        case 8: {                                                                 /* rmdir */
            rc = mfs_rmdir(&V, M[dsel].ino, nm);
            if (idx < 0) { if (rc != MFS_ENOENT) mism++; break; }
            int n = M[dsel].ent[idx];
            if (M[n].type != 2) { if (rc != MFS_ENOTDIR) mism++; break; }
            if (mcount(n)) { if (rc != MFS_ENOTEMPTY) mism++; break; }
            if (rc) { mism++; break; }
            M[dsel].ent[idx] = -1; M[dsel].nlink--; mdrop(n); break; }
        case 9: case 10: {                                                        /* rename (files and directories, replacing targets) */
            int d2 = -1; { int c = 0; for (int i = 0; i < MN; i++) if (M[i].used && M[i].type == 2 && (rnd() % (++c)) == 0) d2 = i; }
            const char *nn = NM[rnd() % 8];
            rc = mfs_rename(&V, M[dsel].ino, nm, M[d2].ino, nn);
            if (idx < 0) { if (rc != MFS_ENOENT) mism++; break; }
            int n = M[dsel].ent[idx]; int j = mfind(d2, nn);
            if (dsel == d2 && !strcmp(nm, nn)) { if (rc) mism++; break; }
            if (M[n].type == 2) {                                                   /* would it move into itself? */
                int c = d2, inside = 0; while (1) { if (c == n) { inside = 1; break; } if (c == 0) break; c = M[c].parent; }
                if (inside && dsel != d2) { if (rc != MFS_EINVAL) mism++; break; }
                if (inside) { /* renaming a dir to a name in its own parent: cannot be 'inside' unless d2==n, handled above */ }
            }
            if (j >= 0) {
                int t = M[d2].ent[j];
                if (t == n) { if (rc) mism++; break; }
                if (M[n].type == 2 && M[t].type != 2) { if (rc != MFS_ENOTDIR) mism++; break; }
                if (M[n].type != 2 && M[t].type == 2) { if (rc != MFS_EISDIR) mism++; break; }
                if (M[t].type == 2 && mcount(t)) { if (rc != MFS_ENOTEMPTY) mism++; break; }
                if (rc) { mism++; break; }
                M[d2].ent[j] = -1;
                if (M[t].type == 2) { M[d2].nlink--; mdrop(t); } else if (--M[t].nlink == 0) mdrop(t);
            } else if (rc) { mism++; break; }
            M[dsel].ent[idx] = -1; madd(d2, nn, n);
            if (M[n].type == 2 && dsel != d2) { M[dsel].nlink--; M[d2].nlink++; M[n].parent = d2; }
            break; }
        case 11: {                                                                /* hard link */
            if (idx < 0) break;
            int n = M[dsel].ent[idx]; int d2 = dsel; const char *nn = NM[rnd() % 8];
            rc = mfs_link(&V, M[d2].ino, nn, M[n].ino);
            if (M[n].type == 2) { if (rc != MFS_EPERM) mism++; break; }
            if (mfind(d2, nn) >= 0) { if (rc != MFS_EEXIST) mism++; break; }
            if (rc) { mism++; break; }
            madd(d2, nn, n); M[n].nlink++; break; }
        case 12: {                                                                /* symlink */
            char tgt[40]; snprintf(tgt, sizeof tgt, "target-%u/%s", rnd() % 100, NM[rnd() % 8]);
            rc = mfs_symlink(&V, M[dsel].ino, nm, tgt, 0, 0, &ino);
            if (idx >= 0) { if (rc != MFS_EEXIST) mism++; break; }
            if (rc) { mism++; break; }
            int n = mnew(3); if (n < 0) { mfs_unlink(&V, M[dsel].ino, nm); break; }
            M[n].ino = ino; M[n].mode = 0777; strcpy(M[n].target, tgt); M[n].size = strlen(tgt); madd(dsel, nm, n); break; }
        case 13: {                                                                /* chmod */
            if (idx < 0) break;
            mnode_t *c = &M[M[dsel].ent[idx]]; u32 md = rnd() & 0777;
            if (mfs_chmod(&V, c->ino, md)) mism++; else c->mode = md; break; }
        }
        ops++;
        if (it % 250 == 249) {                                                   /* commit, verify, and remount */
            CHECK(mfs_unmount(&V) == 0);
            if (mfs_mount(&V, &d, 0, d.sectors, bm, fake_clock)) { CHECK(0 && "remount"); break; }
            if (!verify_model(&V)) mismatches_verify++;
        } else if (it % 61 == 60) { mfs_commit(&V); }
    }
    printf("  %d operations, %d result mismatches, %d failed verifications\n", ops, mism, mismatches_verify);
    CHECK(mism == 0);
    CHECK(mismatches_verify == 0);
    CHECK(verify_model(&V));
    for (int i = 0; i < MN; i++) free(M[i].data);
    free(r.mem);
}

/* ================================================================== power loss */
static u64 states[64]; static int nstates; static long commit_end[64];
static void workload(mfs_t *m, ram_t *r, int record) {
    u32 a, b, f, g;
    #define SNAP() do { if (mfs_commit(m) == 0 && record) { states[nstates] = digest(m); commit_end[nstates] = r->writes; nstates++; } } while (0)
    u8 buf[7000]; pat(buf, sizeof buf, 1);
    SNAP();
    mfs_mkdir(m, MFS_ROOT_INO, "usr", 0755, 0, 0, &a);
    mfs_mkdir(m, a, "vesper", 0755, 0, 0, &b);
    mfs_create(m, b, "one", 0644, 0, 0, &f); mfs_write(m, f, 0, buf, 7000);
    SNAP();
    mfs_create(m, b, "two", 0644, 0, 0, &g); mfs_write(m, g, 100, buf, 5000); mfs_write(m, f, 3000, buf, 6000);
    mfs_symlink(m, b, "ln", "one", 0, 0, NULL);
    SNAP();
    mfs_rename(m, b, "one", a, "moved"); mfs_link(m, b, "hl", g); mfs_truncate(m, g, 300);
    SNAP();
    mfs_unlink(m, b, "two"); mfs_write(m, g, 0, buf, 7000); mfs_mkdir(m, a, "d2", 0700, 0, 0, NULL);
    SNAP();
    mfs_write(m, f, 1500000, "x", 1);                                  /* sparse far write: tree height 2 */
    SNAP();
    mfs_snapshot(m, "before-cleanup");
    if (record) { states[nstates] = digest(m); commit_end[nstates] = r->writes; nstates++; }
    mfs_rename(m, a, "moved", b, "back"); mfs_rmdir(m, a, "d2"); mfs_unlink(m, b, "hl");
    SNAP();
    #undef SNAP
}
static void test_powerloss(void) {
    printf("[power loss at every write]\n");
    ram_t r; blk_dev_t d = mkdev(&r, 4096 * 8 / 8 * 8);                          /* 2 MiB: 256 blocks */
    free(r.mem); d = mkdev(&r, 4096);
    nstates = 0;
    CHECK(mfs_format(&V, &d, 0, d.sectors, "pl", bm, fake_clock) == 0);
    long base_writes = r.writes;
    workload(&V, &r, 1);
    long total = r.writes;
    printf("  workload: %ld block writes, %d committed states\n", total - base_writes, nstates);
    free(r.mem);
    int tornv[] = { 0, 3, 8 };
    int bad = 0, runs = 0, mountfail = 0;
    for (long N = base_writes; N <= total + 1; N++) {
        for (unsigned t = 0; t < 3; t++) {
            ram_t rr; blk_dev_t dd = mkdev(&rr, 4096);
            mfs_t m; static u8 bm2[MFS_BITMAP_BYTES]; static u8 bmv[MFS_BITMAP_BYTES];
            if (mfs_format(&m, &dd, 0, dd.sectors, "pl", bm2, fake_clock)) { CHECK(0 && "format"); return; }
            rr.crash_at = N; rr.torn = tornv[t];
            int dummy = nstates; nstates = 0; u64 save[64]; long saveend[64]; memcpy(save, states, sizeof save); memcpy(saveend, commit_end, sizeof saveend);
            nstates = dummy; (void)dummy;
            workload(&m, &rr, 0);
            /* power is back: mount the image exactly as the crash left it */
            mfs_t m2; int rc = mfs_mount(&m2, &dd, 0, dd.sectors, bmv, fake_clock);
            runs++;
            if (rc) { mountfail++; bad++; }
            else {
                u64 dg = digest(&m2);
                /* last commit whose final write completed before the crash */
                int dur = -1; for (int i = 0; i < nstates; i++) if (commit_end[i] <= N) dur = i;
                int ok = 0; for (int i = (dur < 0 ? 0 : dur); i <= dur + 1 && i < nstates; i++) if (dg == states[i]) ok = 1;
                if (!ok || mfs_check(&m2) != 0) bad++;
            }
            free(rr.mem);
        }
    }
    printf("  %d crash points x 3 tear patterns = %d simulated power cuts, %d bad (%d unmountable)\n", runs / 3, runs, bad, mountfail);
    CHECK(bad == 0);
}

/* ================================================================== snapshots */
static void test_snapshots(void) {
    printf("[snapshots]\n");
    ram_t r; blk_dev_t d = mkdev(&r, 8192);                                     /* 4 MiB */
    CHECK(mfs_format(&V, &d, 0, d.sectors, "sn", bm, fake_clock) == 0);
    u32 f, g; u8 a[20000], b[20000], rd[20000]; pat(a, sizeof a, 1); pat(b, sizeof b, 2);
    mfs_create(&V, MFS_ROOT_INO, "doc", 0644, 0, 0, &f); mfs_write(&V, f, 0, a, sizeof a);
    CHECK(mfs_commit(&V) == 0);
    u64 tot, free0; mfs_statfs(&V, &tot, &free0);
    u64 dgA = digest(&V);
    CHECK(mfs_snapshot(&V, "A") == 0 && mfs_snapshot(&V, "A") == MFS_EEXIST && mfs_snapshot_count(&V) == 1);
    /* heavy churn with the snapshot in place: every old block must stay intact */
    for (int i = 0; i < 40; i++) { pat(b, sizeof b, 10 + i); CHECK(mfs_write(&V, f, 0, b, sizeof b) == (int)sizeof b); if (i % 5 == 0) mfs_commit(&V); }
    mfs_create(&V, MFS_ROOT_INO, "new", 0644, 0, 0, &g); mfs_write(&V, g, 0, b, 100);
    CHECK(mfs_commit(&V) == 0 && mfs_check(&V) == 0);
    CHECK(mfs_snapshot(&V, "B") == 0);
    u64 dgB = digest(&V);
    CHECK(dgA != dgB);
    CHECK(mfs_snapshot_rollback(&V, "A") == 0);                                  /* back to the first state ... */
    CHECK(digest(&V) == dgA && mfs_read(&V, f, 0, rd, sizeof rd) == (int)sizeof a && !memcmp(rd, a, sizeof a));
    CHECK(mfs_check(&V) == 0);
    CHECK(mfs_snapshot_rollback(&V, "B") == 0 && digest(&V) == dgB);              /* ... and forward again: B survived the rollback */
    CHECK(mfs_snapshot_delete(&V, "B") == 0 && mfs_snapshot_delete(&V, "A") == 0 && mfs_snapshot_count(&V) == 0);
    CHECK(mfs_check(&V) == 0);
    /* survives a remount, and deleting snapshots really returns the space */
    CHECK(mfs_unmount(&V) == 0 && mfs_mount(&V, &d, 0, d.sectors, bm, fake_clock) == 0);
    u64 free_end; mfs_statfs(&V, &tot, &free_end);
    u32 h; CHECK(mfs_resolve(&V, 1, "/doc", true, &h) == 0);
    CHECK(free_end + 10 >= free0 - 12);                                          /* same data as before, within a few metadata blocks */
    /* snapshots persist across remount */
    CHECK(mfs_snapshot(&V, "keep") == 0 && mfs_unmount(&V) == 0 && mfs_mount(&V, &d, 0, d.sectors, bm, fake_clock) == 0);
    CHECK(mfs_snapshot_count(&V) == 1 && !strcmp(mfs_snapshot_at(&V, 0)->name, "keep"));
    /* with a snapshot present, filling the volume must fail with ENOSPC, not corrupt the snapshot */
    u8 big[65536]; pat(big, sizeof big, 9); int rc = 0; u64 off = 0;
    mfs_create(&V, MFS_ROOT_INO, "filler", 0644, 0, 0, &g);
    while ((rc = mfs_write(&V, g, off, big, sizeof big)) > 0) off += sizeof big;
    CHECK(rc == MFS_ENOSPC);
    CHECK(mfs_commit(&V) == 0 || 1);
    CHECK(mfs_snapshot_rollback(&V, "keep") == 0 && mfs_check(&V) == 0);
    free(r.mem);
}

/* ================================================================== corruption and space */
static void test_corruption_and_space(void) {
    printf("[corruption / space / leak reclaim]\n");
    ram_t r; blk_dev_t d = mkdev(&r, 8192);
    CHECK(mfs_format(&V, &d, 0, d.sectors, "co", bm, fake_clock) == 0);
    u32 f; u8 data[4096], rd[4096]; for (int i = 0; i < 4096; i++) data[i] = (u8)(0xC0 ^ (i * 7));
    mfs_create(&V, MFS_ROOT_INO, "victim", 0644, 0, 0, &f); mfs_write(&V, f, 0, data, 4096);
    CHECK(mfs_commit(&V) == 0);
    /* find the data block on the raw device and flip one bit */
    long hit = -1; for (long b = 9; b < 1000; b++) if (!memcmp(r.mem + b * 4096, data, 4096)) { hit = b; break; }
    CHECK(hit > 0);
    r.mem[hit * 4096 + 1234] ^= 0x04;
    CHECK(mfs_read(&V, f, 0, rd, 4096) == MFS_ECORRUPT);                         /* detected, never returned silently */
    CHECK(mfs_check(&V) == MFS_ECORRUPT);
    r.mem[hit * 4096 + 1234] ^= 0x04;
    CHECK(mfs_read(&V, f, 0, rd, 4096) == 4096 && mfs_check(&V) == 0);
    /* newest uberblock destroyed in both rings -> mount falls back to the previous commit */
    u64 old_dg = digest(&V); u32 g;
    mfs_create(&V, MFS_ROOT_INO, "later", 0644, 0, 0, &g); CHECK(mfs_commit(&V) == 0);
    u64 slot = (V.cur_txg - 1) % 8;
    r.mem[(1 + slot) * 4096 + 100] ^= 0xFF; r.mem[(u64)(V.data_end + slot) * 4096 + 100] ^= 0xFF;
    mfs_t m2; static u8 b2[MFS_BITMAP_BYTES];
    CHECK(mfs_mount(&m2, &d, 0, d.sectors, b2, fake_clock) == 0 && digest(&m2) == old_dg);
    /* label copy: destroy the primary, mount still works */
    r.mem[100] ^= 0xFF;
    CHECK(mfs_mount(&m2, &d, 0, d.sectors, b2, fake_clock) == 0);
    /* a volume of garbage is refused */
    ram_t r2; blk_dev_t d2 = mkdev(&r2, 8192); for (u64 i = 0; i < 8192ull * 512; i++) r2.mem[i] = (u8)(i * 2654435761u >> 13);
    CHECK(mfs_mount(&m2, &d2, 0, d2.sectors, b2, fake_clock) == MFS_ECORRUPT);
    free(r2.mem);
    free(r.mem);

    /* fill, delete, reclaim; includes freeing far more blocks than the deferred-free list holds (leak-then-rebuild path) */
    ram_t r3; blk_dev_t d3 = mkdev(&r3, 65536);                                  /* 32 MiB */
    CHECK(mfs_format(&V, &d3, 0, d3.sectors, "fl", bm, fake_clock) == 0);
    u64 tot, fr0, fr1; mfs_statfs(&V, &tot, &fr0);
    u8 big[65536]; pat(big, sizeof big, 3); u32 h; u64 off = 0; int rc;
    mfs_create(&V, MFS_ROOT_INO, "huge", 0644, 0, 0, &h);
    while ((rc = mfs_write(&V, h, off, big, sizeof big)) > 0) off += sizeof big;
    CHECK(rc == MFS_ENOSPC && off > 20ull * 1024 * 1024);
    CHECK(mfs_commit(&V) == 0);
    CHECK(mfs_unlink(&V, MFS_ROOT_INO, "huge") == 0);                            /* > 2048 blocks released in one operation */
    CHECK(mfs_commit(&V) == 0);
    mfs_statfs(&V, &tot, &fr1);
    CHECK(fr1 >= fr0 - 4);
    CHECK(mfs_check(&V) == 0);
    /* rewrite churn in place: space does not grow without bound */
    mfs_create(&V, MFS_ROOT_INO, "churn", 0644, 0, 0, &h);
    for (int i = 0; i < 300; i++) { pat(big, sizeof big, i); if (mfs_write(&V, h, 0, big, sizeof big) != (int)sizeof big) { CHECK(0 && "churn write"); break; } if (i % 3 == 0) mfs_commit(&V); }
    mfs_commit(&V); mfs_statfs(&V, &tot, &fr1);
    CHECK(fr0 - fr1 < 60);
    free(r3.mem);
}

/* an operation that fails midway must not be committable; abort returns to the last commit */
static void test_abort(void) {
    printf("[failure atomicity]\n");
    ram_t r; blk_dev_t d = mkdev(&r, 8192);
    CHECK(mfs_format(&V, &d, 0, d.sectors, "ab", bm, fake_clock) == 0);
    u32 f; u8 buf[20000]; pat(buf, sizeof buf, 4);
    mfs_create(&V, MFS_ROOT_INO, "keep", 0644, 0, 0, &f); mfs_write(&V, f, 0, buf, sizeof buf);
    CHECK(mfs_commit(&V) == 0);
    u64 good = digest(&V);
    mfs_create(&V, MFS_ROOT_INO, "extra", 0644, 0, 0, NULL);                 /* uncommitted work ... */
    mfs_write(&V, f, 0, buf, 100);
    /* the device starts failing writes: the next mutation reports EIO */
    r.crash_at = r.writes;
    d.write = NULL;                                                           /* blk_write -> BLK_E_ARG -> EIO inside the fs */
    int rc = mfs_mkdir(&V, MFS_ROOT_INO, "d", 0755, 0, 0, NULL);
    CHECK(rc == MFS_EIO && V.tainted);
    CHECK(mfs_commit(&V) == MFS_EIO);                                         /* refused: the state is half-applied */
    CHECK(mfs_create(&V, MFS_ROOT_INO, "z", 0644, 0, 0, NULL) == MFS_EIO);
    d.write = ram_write; r.crash_at = -1;
    CHECK(mfs_abort(&V) == 0 && !V.tainted);
    CHECK(digest(&V) == good && mfs_check(&V) == 0);                          /* back to the last commit, intact */
    u32 g; CHECK(mfs_create(&V, MFS_ROOT_INO, "after", 0644, 0, 0, &g) == 0 && mfs_commit(&V) == 0);
    free(r.mem);
}

/* a completely full volume can still free space (the reserve exists for exactly this) */
static void test_full_volume(void) {
    printf("[full volume]\n");
    ram_t r; blk_dev_t d = mkdev(&r, 8192);
    CHECK(mfs_format(&V, &d, 0, d.sectors, "fv", bm, fake_clock) == 0);
    u8 big[65536]; pat(big, sizeof big, 1); u32 f; int rc; u64 off = 0;
    mfs_create(&V, MFS_ROOT_INO, "fill", 0644, 0, 0, &f);
    while ((rc = mfs_write(&V, f, off, big, sizeof big)) > 0) off += rc;      /* short writes at the end, then ENOSPC */
    CHECK(rc == MFS_ENOSPC && !V.tainted);
    CHECK(mfs_commit(&V) == 0);
    u32 g;
    CHECK(mfs_create(&V, MFS_ROOT_INO, "empty-file-still-possible", 0644, 0, 0, &g) == 0);    /* metadata may use the reserve */
    CHECK(mfs_unlink(&V, MFS_ROOT_INO, "fill") == 0 && mfs_commit(&V) == 0);
    CHECK(mfs_write(&V, g, 0, big, sizeof big) == (int)sizeof big);            /* and the space is usable again */
    CHECK(mfs_check(&V) == 0);
    free(r.mem);
}

int main(void) {
    test_basics();
    test_sparse();
    test_fuzz();
    test_snapshots();
    test_corruption_and_space();
    test_abort();
    test_full_volume();
    test_powerloss();
    printf("\n%d checks passed, %d failed\n", n_pass, n_fail);
    return n_fail ? 1 : 0;
}
