// SPDX-License-Identifier: BSD-3-Clause
// the real `se` (offline_packages/se.c) on a real MFS volume: who may edit /etc/agni/rc.conf, and does the edit stay
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../drivers/blk.h"
#include "../kernel/mfsfs.h"
#include "../kernel/vfs.h"
#include "../kernel/users.h"
#include "../kernel/twsh.h"

static int n_pass, n_fail;
static void check(int ok, const char *w, int line) { if (ok) n_pass++; else { n_fail++; printf("  FAIL (line %d): %s\n", line, w); } }
#define CHECK(c) check(!!(c), #c, __LINE__)

u32 net_time_ms(void) { return 0; }
void dbg_puts(const char *s) { (void)s; }
u32 df_test_entropy(void) { static u32 c = 7; return c++ * 2654435761u; }

static char out[16384]; static int outn;
void vga_puts(const char *s) { size_t n = strlen(s); if (outn + n < sizeof out - 1) { memcpy(out + outn, s, n); outn += (int)n; out[outn] = 0; } }
void vga_putc(char c) { char t[2] = { c, 0 }; vga_puts(t); }
void vga_puts_col(const char *s, unsigned char f, unsigned char b) { (void)f; (void)b; vga_puts(s); }
int  vga_rows(void) { return 25; }

static const char *const *script; static int spos;
int agni_readline(char *buf, int max) { const char *l = script[spos] ? script[spos++] : "q!"; strncpy(buf, l, (size_t)max - 1); buf[max - 1] = 0; return (int)strlen(buf); }
vfs_node_t *agni_cwd(void) { return vfs_root(); }

static void (*se_main)(int, char **);

extern void se_register(void);

typedef struct { u8 *mem; } ram_t;
static int rr(blk_dev_t *d, u64 l, u32 n, void *b) { memcpy(b, ((ram_t *)d->priv)->mem + l * 512, (size_t)n * 512); return 0; }
static int rw(blk_dev_t *d, u64 l, u32 n, const void *b) { memcpy(((ram_t *)d->priv)->mem + l * 512, b, (size_t)n * 512); return 0; }
static mfs_t V; static u8 bm[MFS_BITMAP_BYTES];
int storage_file_read(const char *path, char *buf, int max) {
    u32 ino; int r = mfs_resolve(&V, 1, path, true, &ino); if (r) return r;
    r = mfs_read(&V, ino, 0, buf, (u32)(max - 1)); if (r >= 0) buf[r] = 0; return r;
}
int storage_file_write(const char *path, const char *text) { (void)path; (void)text; return -1; }

static void run_se(const char *file, const char *const *lines) {
    char *av[3] = { "se", (char *)file, NULL };
    script = lines; spos = 0; outn = 0; out[0] = 0;
    se_main(2, av);
}
static int slurp(const char *path, char *buf, int max) {
    vfs_node_t *n = vfs_resolve(vfs_root(), path); if (!n) return -1;
    int r = vfs_read(n, 0, buf, (u32)max - 1); if (r >= 0) buf[r] = 0; return r;
}

int main(void) {
    ram_t r; r.mem = calloc(16384, 512);
    blk_dev_t d; memset(&d, 0, sizeof d); d.priv = &r; d.sector_size = 512; d.sectors = 16384; d.read = rr; d.write = rw;
    CHECK(mfs_format(&V, &d, 0, d.sectors, "t", bm, NULL) == 0 && mfs_make_skeleton(&V) == 0);
    vfs_init(); vfs_mount_mfs(vfs_root(), &V);
    users_init(); user_add("alice");
    se_register(); { vfs_node_t *sn = vfs_find_child(vfs_dir_bin, "se"); se_main = sn ? sn->run : NULL; } CHECK(se_main != NULL);

    static char before[4096], after[4096];
    int blen = slurp("/etc/agni/rc.conf", before, sizeof before);
    CHECK(blen > 100 && strncmp(before, "# /etc/agni/rc.conf", 19) == 0);
    { u32 mode, uid, gid, nl; u64 sz, mt; vfs_stat(vfs_resolve(vfs_root(), "/etc/agni/rc.conf"), &mode, &uid, &gid, &nl, &sz, &mt); CHECK((mode & 0777) == 0644 && uid == 0); }

    printf("[an ordinary user cannot write it, and nothing changes]\n");
    CHECK(user_switch("alice") == 1);
    { const char *s[] = { "r 1 # hacked", "wq", NULL }; run_se("/etc/agni/rc.conf", s); }
    CHECK(strstr(out, "you may not write it") && strstr(out, "aegis se"));
    CHECK(slurp("/etc/agni/rc.conf", after, sizeof after) == blen && !strcmp(before, after));
    { const char *s[] = { "a x", "wq", NULL }; run_se("/etc/brandnew", s); }
    CHECK(strstr(out, "permission denied") && !vfs_resolve(vfs_root(), "/etc/brandnew"));

    printf("[root edits it: aegis and su both end up here]\n");
    CHECK(user_switch("root") == 1);
    { const char *s[] = { "r 1 # edited as root", "wq", NULL }; run_se("/etc/agni/rc.conf", s); }
    CHECK(strstr(out, "saved "));
    CHECK(slurp("/etc/agni/rc.conf", after, sizeof after) > 0 && strncmp(after, "# edited as root\n", 17) == 0);
    CHECK(strstr(after, "hostname=\"vesperos1\"") != NULL && strstr(after, "hespernetd_enable_init") != NULL);       // the rest is intact
    { const char *s[] = { "d 1", "q", "q!", NULL }; static char keep[4096]; slurp("/etc/agni/rc.conf", keep, sizeof keep);
      run_se("/etc/agni/rc.conf", s); CHECK(strstr(out, "unsaved changes")); slurp("/etc/agni/rc.conf", after, sizeof after); CHECK(!strcmp(keep, after)); }  // q refuses, q! discards
    { const char *s[] = { "r 9999 x", "zap", "q", NULL }; run_se("/etc/agni/rc.conf", s); CHECK(strstr(out, "no such line") && strstr(out, "unknown command")); }

    printf("[it is on the disk: unmount and mount again]\n");
    CHECK(mfs_unmount(&V) == 0 && mfs_mount(&V, &d, 0, d.sectors, bm, NULL) == 0);
    vfs_init(); vfs_mount_mfs(vfs_root(), &V);
    CHECK(slurp("/etc/agni/rc.conf", after, sizeof after) > 0 && strncmp(after, "# edited as root\n", 17) == 0);

    printf("[new files, directories, other errors]\n");
    { const char *s[] = { "a hello", "a world", "wq", NULL }; run_se("/etc/newfile", s); CHECK(strstr(out, "(new file)")); }
    CHECK(slurp("/etc/newfile", after, sizeof after) == 12 && !strcmp(after, "hello\nworld\n"));
    { u32 mode, uid, gid, nl; u64 sz, mt; vfs_stat(vfs_resolve(vfs_root(), "/etc/newfile"), &mode, &uid, &gid, &nl, &sz, &mt); CHECK(vfs_resolve(vfs_root(), "/etc/newfile")->on_mfs && uid == 0); }
    { const char *s[] = { NULL }; run_se("/etc", s); CHECK(strstr(out, "not a file")); }
    { const char *s[] = { NULL }; run_se("/nodir/file", s); CHECK(strstr(out, "no such directory")); }
    { const char *s[] = { "p", "q", NULL }; run_se("/etc/newfile", s); CHECK(strstr(out, "   1  hello") && strstr(out, "   2  world")); }
    { const char *s[] = { "a x", "w", "a y", "wq", NULL }; run_se("/etc/newfile", s); }
    CHECK(slurp("/etc/newfile", after, sizeof after) == 16 && !strcmp(after, "hello\nworld\nx\ny\n"));      // w keeps the editor open, a later wq saves again

    free(r.mem);
    printf("\n%d checks passed, %d failed\n", n_pass, n_fail);
    return n_fail ? 1 : 0;
}
