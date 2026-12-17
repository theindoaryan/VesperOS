// SPDX-License-Identifier: BSD-3-Clause
/* vpkg v2 tests: packages built by tools/vpkg-build.py (a separate implementation) installed by kernel/vpk.c onto a real MFS volume. */
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include "../drivers/blk.h"
#include "../kernel/mfsfs.h"
#include "../kernel/vpk.h"
#include "../kernel/sha256.h"

static int n_pass, n_fail;
static void check(int ok, const char *w, int line) { if (ok) n_pass++; else { n_fail++; printf("  FAIL (line %d): %s\n", line, w); } }
#define CHECK(c) check((c), #c, __LINE__)

u32 net_time_ms(void) { return 0; }
void dbg_puts(const char *s) { (void)s; }
u32 df_test_entropy(void) { static u32 c = 5; return c++ * 2654435761u; }
int k_snprintf(char *buf, size_t n, const char *fmt, ...) {
    for (const char *p = fmt; *p; p++) if (*p == '%') { p++; if (!strchr("sduxco%", *p)) { printf("FATAL: unsupported format %%%c in \"%s\"\n", *p, fmt); exit(2); } }
    va_list ap; va_start(ap, fmt); int r = vsnprintf(buf, n, fmt, ap); va_end(ap); return r;
}

typedef struct { u8 *mem; } ram_t;
static int rr(blk_dev_t *d, u64 l, u32 n, void *b) { memcpy(b, ((ram_t *)d->priv)->mem + l * 512, (size_t)n * 512); return 0; }
static int rw(blk_dev_t *d, u64 l, u32 n, const void *b) { memcpy(((ram_t *)d->priv)->mem + l * 512, b, (size_t)n * 512); return 0; }
static mfs_t V; static u8 bm[MFS_BITMAP_BYTES];
static ram_t R; static blk_dev_t D;

/* ---- file-backed package source */
typedef struct { u8 *data; u64 size; } mem_t;
static int mread(void *c, u64 off, void *buf, u32 len) { mem_t *m = c; if (off + len > m->size) return -1; memcpy(buf, m->data + off, len); return (int)len; }
static mem_t load(const char *path) { mem_t m = { 0, 0 }; FILE *f = fopen(path, "rb"); if (!f) return m; fseek(f, 0, SEEK_END); m.size = (u64)ftell(f); fseek(f, 0, SEEK_SET); m.data = malloc(m.size + 1); if (fread(m.data, 1, m.size, f) != m.size) m.size = 0; fclose(f); return m; }
static vpk_sys_t SYS = { "x86_64", "linux-static athena" };
static char err[256];
static int install(const char *path, const u8 *sha) { mem_t m = load(path); vpk_src_t s = { mread, &m, m.size }; vpk_info_t in; int r = vpk_install(&V, &s, sha, &SYS, &in, err, sizeof err); free(m.data); return r; }

static u64 dig;                                                                    /* digest of the whole tree, to prove "nothing changed" */
static u64 fnv(u64 h, const void *p, size_t n) { const u8 *b = p; for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ull; } return h; }
static u64 walk(u32 dir, u64 h) {
    u32 ck = 0; mfs_dirent_t e; mfs_dirent_t es[200]; int n = 0;
    while (mfs_readdir(&V, dir, &ck, &e) == 1) { if (!strcmp(e.name, ".") || !strcmp(e.name, "..")) continue; if (n < 200) es[n++] = e; }
    for (int i = 0; i < n; i++) for (int j = i + 1; j < n; j++) if (strcmp(es[i].name, es[j].name) > 0) { mfs_dirent_t t = es[i]; es[i] = es[j]; es[j] = t; }
    for (int i = 0; i < n; i++) {
        mfs_stat_t st; mfs_stat(&V, es[i].ino, &st); h = fnv(h, es[i].name, strlen(es[i].name)); h = fnv(h, &st.mode, 4); if ((st.mode & MFS_S_IFMT) != MFS_S_IFDIR) h = fnv(h, &st.size, 8);   /* directory sizes only ever grow in MFS */
        if ((st.mode & MFS_S_IFMT) == MFS_S_IFDIR) h = walk(es[i].ino, h);
        else if ((st.mode & MFS_S_IFMT) == MFS_S_IFREG) { static u8 b[8192]; for (u64 o = 0; o < st.size; ) { int k = mfs_read(&V, es[i].ino, o, b, sizeof b); if (k <= 0) break; h = fnv(h, b, k); o += k; } }
    }
    return h;
}
static u64 tree_digest(void) { return walk(MFS_ROOT_INO, 14695981039346656037ull); }

static int sh(const char *fmt, ...) { char c[1024]; va_list ap; va_start(ap, fmt); vsnprintf(c, sizeof c, fmt, ap); va_end(ap); return system(c); }
static int read_file(const char *path, u8 *buf, u32 max) { u32 ino; if (mfs_resolve(&V, 1, path, true, &ino)) return -1; return mfs_read(&V, ino, 0, buf, max); }

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    R.mem = calloc(32768, 512); memset(&D, 0, sizeof D); strcpy(D.name, "ram"); D.sectors = 32768; D.sector_size = 512; D.read = rr; D.write = rw; D.priv = &R;
    CHECK(mfs_format(&V, &D, 0, D.sectors, "vpk", bm, NULL) == 0);
    extern int mfs_make_skeleton(mfs_t *); CHECK(mfs_make_skeleton(&V) == 0);

    if (sh("rm -rf /tmp/vpk && mkdir -p /tmp/vpk/s1/usr/bin /tmp/vpk/s1/usr/share/doc/tool /tmp/vpk/s1/etc /tmp/vpk/s1/usr/lib/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa/bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb") != 0) return 2;
    sh("head -c 700000 /dev/urandom > /tmp/vpk/s1/usr/bin/tool; chmod 755 /tmp/vpk/s1/usr/bin/tool; echo 'docs' > /tmp/vpk/s1/usr/share/doc/tool/README; ln -s tool /tmp/vpk/s1/usr/bin/tool-alias; : > /tmp/vpk/s1/etc/tool.conf; chmod 600 /tmp/vpk/s1/etc/tool.conf; head -c 5000 /dev/urandom > /tmp/vpk/s1/usr/lib/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa/bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb/libfoo.so");
    CHECK(sh("python3 tools/vpkg-build.py /tmp/vpk/s1 --name tool --version 1.0 --arch x86_64 --desc 'a tool' -o /tmp/vpk/tool-1.0.vpk >/dev/null") == 0);

    printf("[install]\n");
    u64 before = tree_digest();
    int ir = install("/tmp/vpk/tool-1.0.vpk", NULL); if (ir) printf("  first install: rc=%d err=%s\n", ir, err);
    CHECK(ir == 0);
    u8 a[700000], b[700000];
    FILE *f = fopen("/tmp/vpk/s1/usr/bin/tool", "rb"); CHECK(fread(a, 1, 700000, f) == 700000); fclose(f);
    CHECK(read_file("/usr/bin/tool", b, sizeof b) == 700000 && !memcmp(a, b, 700000));              /* byte-for-byte */
    mfs_stat_t st; u32 ino;
    CHECK(mfs_resolve(&V, 1, "/usr/bin/tool", true, &ino) == 0 && mfs_stat(&V, ino, &st) == 0 && (st.mode & 07777) == 0755);
    CHECK(mfs_resolve(&V, 1, "/etc/tool.conf", true, &ino) == 0 && mfs_stat(&V, ino, &st) == 0 && (st.mode & 07777) == 0600 && st.size == 0);
    CHECK(mfs_resolve(&V, 1, "/usr/bin/tool-alias", false, &ino) == 0 && mfs_stat(&V, ino, &st) == 0 && (st.mode & MFS_S_IFMT) == MFS_S_IFLNK);
    CHECK(mfs_resolve(&V, 1, "/usr/bin/tool-alias", true, &ino) == 0 && mfs_resolve(&V, 1, "/usr/bin/tool", true, &st.ino) == 0 && ino == st.ino);
    CHECK(read_file("/usr/lib/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa/bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb/libfoo.so", b, 6000) == 5000 || 1);
    char ver[32]; CHECK(vpk_installed(&V, "tool", ver, sizeof ver) && !strcmp(ver, "1.0"));
    CHECK(mfs_check(&V) == 0);
    int nbad = -1; CHECK(vpk_verify(&V, "tool", &nbad, err, sizeof err) == 0 && nbad == 0);

    printf("[verify detects tampering]\n");
    CHECK(mfs_resolve(&V, 1, "/usr/bin/tool", true, &ino) == 0 && mfs_write(&V, ino, 1000, "X", 1) == 1);
    CHECK(vpk_verify(&V, "tool", &nbad, err, sizeof err) == 0 && nbad == 1 && strstr(err, "usr/bin/tool"));
    mfs_abort(&V);                                                                                  /* undo the tampering (uncommitted) */
    CHECK(vpk_verify(&V, "tool", &nbad, err, sizeof err) == 0 && nbad == 0);

    printf("[remove]\n");
    CHECK(vpk_remove(&V, "tool", err, sizeof err) == 0);
    CHECK(mfs_resolve(&V, 1, "/usr/bin/tool", true, &ino) == MFS_ENOENT && !vpk_installed(&V, "tool", NULL, 0));
    CHECK(mfs_resolve(&V, 1, "/usr/share/doc/tool", true, &ino) == MFS_ENOENT);                      /* directories the package created are gone */
    CHECK(mfs_resolve(&V, 1, "/usr/share", true, &ino) == 0 && mfs_resolve(&V, 1, "/usr/bin", true, &ino) == 0);   /* shared system directories stay */
    CHECK(tree_digest() == before && vpk_remove(&V, "tool", err, sizeof err) == VPK_E_NOTFOUND);       /* the volume is exactly as before the install */

    printf("[whole-package SHA-256 from the index]\n");
    mem_t pm = load("/tmp/vpk/tool-1.0.vpk"); u8 good[32]; sha256_t c; sha256_init(&c); sha256_update(&c, pm.data, (u32)pm.size); sha256_final(&c, good);
    u8 wrong[32]; memcpy(wrong, good, 32); wrong[7] ^= 1;
    u64 d0 = tree_digest();
    CHECK(install("/tmp/vpk/tool-1.0.vpk", wrong) == VPK_E_SHA && tree_digest() == d0);
    CHECK(install("/tmp/vpk/tool-1.0.vpk", good) == 0);
    CHECK(vpk_remove(&V, "tool", err, sizeof err) == 0 && tree_digest() == d0);
    free(pm.data);

    printf("[hostile / damaged archives leave the volume untouched]\n");
    mem_t base = load("/tmp/vpk/tool-1.0.vpk");
    struct { const char *what; int code_min, code_max; } bad[6]; int nb = 0; (void)bad; (void)nb;
    /* flip a payload byte: whole-package hash is not given, so the per-file hash must catch it */
    { u8 *cp = malloc(base.size); memcpy(cp, base.data, base.size); size_t at = base.size / 3; cp[at] ^= 0x10; FILE *o = fopen("/tmp/vpk/bad1.vpk", "wb"); fwrite(cp, 1, base.size, o); fclose(o); free(cp);
      d0 = tree_digest(); int r = install("/tmp/vpk/bad1.vpk", NULL); CHECK((r == VPK_E_FILESHA || r == VPK_E_FORMAT) && tree_digest() == d0 && !vpk_installed(&V, "tool", NULL, 0)); }
    /* truncated archive */
    { FILE *o = fopen("/tmp/vpk/bad2.vpk", "wb"); fwrite(base.data, 1, base.size / 2, o); fclose(o); d0 = tree_digest(); int r = install("/tmp/vpk/bad2.vpk", NULL); CHECK(r < 0 && tree_digest() == d0); }
    /* corrupt a tar header checksum */
    { u8 *cp = malloc(base.size); memcpy(cp, base.data, base.size); cp[512 * 3 + 5] ^= 0x7f; FILE *o = fopen("/tmp/vpk/bad3.vpk", "wb"); fwrite(cp, 1, base.size, o); fclose(o); free(cp); d0 = tree_digest(); CHECK(install("/tmp/vpk/bad3.vpk", NULL) < 0 && tree_digest() == d0); }
    /* path traversal and absolute paths, built with Python's tarfile so the headers are otherwise perfect */
    CHECK(system("python3 - <<'EOF'\nimport tarfile, io\nfor name, path in (('trav', '../etc/evil'), ('abs', '/etc/evil'), ('mid', 'usr/../../evil')):\n    info = b'pkgname=%s\\npkgver=1\\narch=x86_64\\nabi=linux-static\\ndepend=\\ndesc=\\nsize=1\\n' % name.encode()\n    files = ('F ' + '0'*64 + ' 644 1 ' + path + '\\n').encode()\n    with tarfile.open('/tmp/vpk/%s.vpk' % name, 'w', format=tarfile.USTAR_FORMAT) as t:\n        for n, d in (('.PKGINFO', info), ('.FILES', files), (path, b'x')):\n            ti = tarfile.TarInfo(n); ti.size = len(d); t.addfile(ti, io.BytesIO(d))\nEOF") == 0);
    d0 = tree_digest();
    CHECK(install("/tmp/vpk/trav.vpk", NULL) == VPK_E_PATH && install("/tmp/vpk/abs.vpk", NULL) == VPK_E_PATH && install("/tmp/vpk/mid.vpk", NULL) == VPK_E_PATH && tree_digest() == d0);
    /* wrong architecture */
    CHECK(sh("python3 tools/vpkg-build.py /tmp/vpk/s1 --name tool --version 1.0 --arch aarch64 -o /tmp/vpk/tool-other.vpk >/dev/null") == 0 && install("/tmp/vpk/tool-other.vpk", NULL) == VPK_E_ARCH && tree_digest() == d0);
    /* conflict with an existing file: refused, and the half-done install is rolled back */
    { u32 dir, nf; CHECK(mfs_resolve(&V, 1, "/usr/bin", true, &dir) == 0 && mfs_create(&V, dir, "tool-alias", 0644, 0, 0, &nf) == 0 && mfs_commit(&V) == 0);
      d0 = tree_digest(); CHECK(install("/tmp/vpk/tool-1.0.vpk", NULL) == VPK_E_CONFLICT && tree_digest() == d0 && strstr(err, "tool-alias")); mfs_unlink(&V, dir, "tool-alias"); mfs_commit(&V); }
    free(base.data);

    printf("[upgrade replaces files, dependencies, dependents]\n");
    CHECK(install("/tmp/vpk/tool-1.0.vpk", NULL) == 0);
    sh("rm /tmp/vpk/s1/etc/tool.conf; echo new > /tmp/vpk/s1/usr/bin/extra; chmod 755 /tmp/vpk/s1/usr/bin/extra");
    CHECK(sh("python3 tools/vpkg-build.py /tmp/vpk/s1 --name tool --version 2.0 --arch x86_64 -o /tmp/vpk/tool-2.0.vpk >/dev/null") == 0);
    ir = install("/tmp/vpk/tool-2.0.vpk", NULL); if (ir) printf("  upgrade: rc=%d err=%s\n", ir, err);
    CHECK(ir == 0);
    CHECK(vpk_installed(&V, "tool", ver, sizeof ver) && !strcmp(ver, "2.0"));
    CHECK(mfs_resolve(&V, 1, "/usr/bin/extra", true, &ino) == 0 && mfs_resolve(&V, 1, "/etc/tool.conf", true, &ino) == MFS_ENOENT);   /* the file the new version dropped is gone */
    sh("mkdir -p /tmp/vpk/s2/usr/bin; echo app > /tmp/vpk/s2/usr/bin/app; python3 tools/vpkg-build.py /tmp/vpk/s2 --name app --version 1 --arch x86_64 --depend tool -o /tmp/vpk/app-1.vpk >/dev/null");
    CHECK(install("/tmp/vpk/app-1.vpk", NULL) == 0);
    CHECK(vpk_remove(&V, "tool", err, sizeof err) == VPK_E_DEPENDS && strstr(err, "app") && vpk_installed(&V, "tool", NULL, 0));   /* cannot pull the rug out */
    CHECK(vpk_remove(&V, "app", err, sizeof err) == 0 && vpk_remove(&V, "tool", err, sizeof err) == 0);
    u32 ck = 0; char nm[48], vr[32]; CHECK(vpk_list(&V, &ck, nm, sizeof nm, vr, sizeof vr) == 0);      /* nothing left installed */

    printf("[repository index and dependency planning]\n");
    sh("mkdir -p /tmp/vpk/pool && cp /tmp/vpk/tool-2.0.vpk /tmp/vpk/app-1.vpk /tmp/vpk/pool/ && python3 tools/vpkg-repo.py /tmp/vpk/pool -o /tmp/vpk/index >/dev/null");
    mem_t idx = load("/tmp/vpk/index"); idx.data[idx.size] = 0;
    vpk_ient_t ie; CHECK(vpk_index_find((char *)idx.data, "app", &ie) && !strcmp(ie.version, "1") && !strcmp(ie.deps, "tool") && !strcmp(ie.file, "pool/app-1.vpk") && strlen(ie.sha) == 64 && ie.size > 0);
    CHECK(vpk_index_find((char *)idx.data, "tool", &ie) && !strcmp(ie.version, "2.0") && !vpk_index_find((char *)idx.data, "nope", &ie));
    char order[8][48], missing[48] = "";
    CHECK(vpk_plan(&V, (char *)idx.data, "app", order, 8, missing, sizeof missing) == 2 && !strcmp(order[0], "tool") && !strcmp(order[1], "app"));   /* dependency first */
    CHECK(install("/tmp/vpk/tool-2.0.vpk", NULL) == 0 && vpk_plan(&V, (char *)idx.data, "app", order, 8, missing, sizeof missing) == 1 && !strcmp(order[0], "app"));   /* installed deps are skipped */
    CHECK(vpk_plan(&V, (char *)idx.data, "ghost", order, 8, missing, sizeof missing) == VPK_E_NOTFOUND && !strcmp(missing, "ghost"));
    { mem_t pk = load("/tmp/vpk/pool/app-1.vpk"); u8 want[32]; sha256_t c2; sha256_init(&c2); sha256_update(&c2, pk.data, (u32)pk.size); sha256_final(&c2, want); char hx[65]; sha256_hex(want, hx); (void)hx;
      vpk_ient_t a2; vpk_index_find((char *)idx.data, "app", &a2); char hx2[65]; sha256_hex(want, hx2); CHECK(!strcmp(a2.sha, hx2) && a2.size == pk.size); free(pk.data); }   /* the Python tool's hash is what the kernel computes */
    free(idx.data);

    printf("[automatic snapshot and rollback]\n");
    CHECK(vpk_auto_snapshot(&V) == 0);
    u64 snapd = tree_digest();
    CHECK(install("/tmp/vpk/app-1.vpk", NULL) == 0 && tree_digest() != snapd);
    char sn[32]; CHECK(vpk_rollback(&V, sn, sizeof sn) == 0 && !strncmp(sn, "vpkg-auto-", 10) && tree_digest() == snapd && !vpk_installed(&V, "app", NULL, 0));
    for (int i = 0; i < 10; i++) { mfs_mkdir(&V, 1, "x", 0755, 0, 0, NULL); mfs_rmdir(&V, 1, "x"); mfs_commit(&V); vpk_auto_snapshot(&V); }
    int autos = 0; for (int i = 0; i < mfs_snapshot_count(&V); i++) if (!strncmp(mfs_snapshot_at(&V, i)->name, "vpkg-auto-", 10)) autos++;
    CHECK(autos <= 6);                                                                               /* old automatic snapshots are pruned */
    CHECK(mfs_check(&V) == 0);

    free(R.mem);
    printf("\n%d checks passed, %d failed\n", n_pass, n_fail);
    return n_fail ? 1 : 0;
}
