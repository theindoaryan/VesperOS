// SPDX-License-Identifier: BSD-3-Clause
#include "vpkg_cmd.h"
#include "vpk.h"
#include "sha256.h"
#include "storage_mount.h"
#include "netfetch.h"
#include "vga.h"
#include "vfs.h"
#include "string.h"
#include "athenalibc.h"
#include "../include/arch.h"

#define REPO_FILE  "/etc/vpkg/repo"
#define INDEX_FILE "/var/lib/vpkg/index"
static char index_text[32768];
static const vpk_sys_t SYS = { VESPER_ARCH, "linux-static athena" };

vfs_node_t *vpkg_cwd(void);
static void say(const char *s) { vga_puts(s); }
static void err_line(const char *what, int code, const char *detail) {
    vga_puts_col("vpkg: ", VGA_LIGHT_RED, VGA_BLACK); say(what); say(" (error "); vga_put_dec((u32)(-code)); say(")");
    if (detail && detail[0]) { say(": "); say(detail); }
    vga_putc('\n');
}
static int load_index(void) { int r = storage_file_read(INDEX_FILE, index_text, sizeof index_text); if (r < 0) { index_text[0] = 0; return r; } return r; }
static bool get_repo(char *url, u32 n) { int r = storage_file_read(REPO_FILE, url, (int)n); if (r <= 0) return false; for (int i = 0; url[i]; i++) if (url[i] == '\n' || url[i] == '\r') url[i] = 0; return url[0] != 0; }

typedef struct { u32 ino; } fsrc_t;
static int fread_cb(void *c, u64 off, void *buf, u32 len) { return mfs_read(storage_mfs(), ((fsrc_t *)c)->ino, off, buf, len); }

static bool hex2bin(const char *h, u8 *o) { for (int i = 0; i < 32; i++) { u32 v = 0; for (int k = 0; k < 2; k++) { char c = h[2 * i + k]; v <<= 4; if (c >= '0' && c <= '9') v |= (u32)(c - '0'); else if (c >= 'a' && c <= 'f') v |= (u32)(c - 'a' + 10); else return false; } o[i] = (u8)v; } return true; }

static int install_file(const char *path, const u8 *sha) {
    mfs_t *m = storage_mfs(); u32 ino; mfs_stat_t st;
    int r = mfs_resolve(m, MFS_ROOT_INO, path, true, &ino);
    if (r || mfs_stat(m, ino, &st)) { say("vpkg: no such file: "); say(path); vga_putc('\n'); return -1; }
    fsrc_t fs = { ino }; vpk_src_t src = { fread_cb, &fs, st.size };
    vpk_info_t info; char err[200];
    if (vpk_auto_snapshot(m) != 0) say("vpkg: (could not take a rollback snapshot, continuing)\n");
    r = vpk_install(m, &src, sha, &SYS, &info, err, sizeof err);
    if (r) { err_line("install failed, nothing was changed", r, err); return r; }
    say("installed "); say(info.name); say(" "); say(info.version); say(" ("); vga_put_dec(info.nfiles); say(" files, "); vga_put_dec((u32)info.bytes); say(" bytes)\n");
    storage_autosnap_update();                                          // MFS.conf: snapshot after an update
    if (k_streq(info.abi, "athena")) say("  built for AthenaLibc: runs once the user-space libc exists\n");
    else say("  note: programs run once the kernel has user mode (see docs/USERLAND.md); the package is installed and verified\n");
    return 0;
}

static void cmd_update(void) {
    char repo[200], url[300]; u32 n = 0;
    if (!get_repo(repo, sizeof repo)) { say("vpkg: no repository set. Use: vpkg repo http://<host>:<port>/x86_64   (the directory that contains `index`)\n"); return; }
    k_snprintf(url, sizeof url, "%s/index", repo);
    int r = netfetch_to_file(url, "/var/lib/vpkg/index", &n, false);
    if (r) { err_line("cannot fetch the index", r, url); return; }
    load_index();
    if (k_strncmp(index_text, "vpkg-index 1", 12) != 0) { say("vpkg: that is not a vpkg index\n"); return; }
    int cnt = 0; for (const char *p = index_text; *p; p++) if ((p == index_text || p[-1] == '\n') && p[0] == 'P' && p[1] == ' ') cnt++;
    vga_put_dec((u32)cnt); say(" package(s) available from "); say(repo); vga_putc('\n');
}

static void cmd_search(const char *q) {
    if (load_index() < 0) { say("vpkg: no index yet; run `vpkg update`\n"); return; }
    int shown = 0;
    for (const char *p = index_text; *p; ) {
        const char *e = p; while (*e && *e != '\n') e++;
        if (p[0] == 'P' && p[1] == ' ') {
            char name[48]; u32 i = 0; const char *c = p + 2; while (*c && *c != ' ' && i < 47) name[i++] = *c++; name[i] = 0;
            if (!q || !q[0] || k_strstr(name, q)) {
                vpk_ient_t ie; vpk_index_find(index_text, name, &ie);
                vga_puts_col(ie.name, VGA_LIGHT_GREEN, VGA_BLACK); say(" "); say(ie.version); say(vpk_installed(storage_mfs(), ie.name, NULL, 0) ? "  [installed]  " : "  "); say(ie.desc); vga_putc('\n'); shown++;
            }
        }
        p = *e ? e + 1 : e;
    }
    if (!shown) say("no matching packages\n");
}

static void cmd_install_name(const char *name) {
    mfs_t *m = storage_mfs(); char repo[200], missing[48] = "";
    if (load_index() < 0) { say("vpkg: no index yet; run `vpkg repo <url>` then `vpkg update`\n"); return; }
    if (!get_repo(repo, sizeof repo)) { say("vpkg: no repository set (vpkg repo <url>)\n"); return; }
    static char order[12][48];
    int n = vpk_plan(m, index_text, name, order, 12, missing, sizeof missing);
    if (n == VPK_E_NOTFOUND) { say("vpkg: no package named '"); say(missing); say("' in the index\n"); return; }
    if (n < 0) { err_line("cannot plan the install (dependency loop?)", n, NULL); return; }
    if (n == 0) { say(name); say(" is already installed\n"); return; }
    say("will install:"); for (int i = 0; i < n; i++) { say(" "); say(order[i]); } vga_putc('\n');
    for (int i = 0; i < n; i++) {
        vpk_ient_t ie; vpk_index_find(index_text, order[i], &ie);
        if (!k_streq(ie.arch, SYS.arch)) { say("vpkg: "); say(ie.name); say(" is built for "); say(ie.arch); say(", this kernel is "); say(SYS.arch); vga_putc('\n'); return; }
        char url[400], dest[160]; k_snprintf(url, sizeof url, "%s/%s", repo, ie.file);
        const char *base = ie.file; for (const char *c = ie.file; *c; c++) if (*c == '/') base = c + 1;
        k_snprintf(dest, sizeof dest, "/var/cache/vpkg/%s", base);
        say("fetching "); say(ie.name); say(" ... ");
        u32 got = 0; int r = netfetch_to_file(url, dest, &got, false);
        if (r) { vga_putc('\n'); err_line("download failed", r, url); return; }
        vga_put_dec(got); say(" bytes\n");
        if (got != ie.size) { say("vpkg: size differs from the index; refusing\n"); return; }
        u8 want[32]; if (!hex2bin(ie.sha, want)) { say("vpkg: bad hash in the index\n"); return; }
        if (install_file(dest, want)) return;
    }
}

bool vpkg2_command(int argc, char **argv) {
    if (argc < 2) return false;
    const char *c = argv[1]; mfs_t *m = storage_mfs();
    if (k_streq(c, "repo")) {
        if (argc < 3) { char u[200]; say(get_repo(u, sizeof u) ? u : "(none)"); vga_putc('\n'); return true; }
        storage_file_write(REPO_FILE, argv[2]); say("repository set\n"); return true;
    }
    if (k_streq(c, "update")) { cmd_update(); return true; }
    if (k_streq(c, "search")) { cmd_search(argc > 2 ? argv[2] : NULL); return true; }
    if (k_streq(c, "info") && argc > 2) {
        char ver[32]; bool inst = vpk_installed(m, argv[2], ver, sizeof ver);
        vpk_ient_t ie; bool in_idx = load_index() >= 0 && vpk_index_find(index_text, argv[2], &ie);
        if (!inst && !in_idx) return false;
        say(argv[2]);
        if (inst) { say("  installed "); say(ver); }
        if (in_idx) {
            say("  available "); say(ie.version); say("  ("); say(ie.arch); say(", "); say(ie.abi); say(")\n");
            if (ie.deps[0]) { say("  depends: "); say(ie.deps); vga_putc('\n'); }
            if (ie.desc[0]) { say("  "); say(ie.desc); }
        }
        vga_putc('\n');
        return true;
    }
    if (k_streq(c, "verify")) {
        u32 ck = 0; char nm[48], vr[32]; int total = 0;
        while (vpk_list(m, &ck, nm, sizeof nm, vr, sizeof vr)) {
            if (argc > 2 && !k_streq(nm, argv[2])) continue;
            int nb = 0; char err[200];
            vpk_verify(m, nm, &nb, err, sizeof err);
            total++;
            say(nm);
            if (nb) { say("  MODIFIED: "); say(err); say(" ("); vga_put_dec((u32)nb); say(" file(s))"); }
            else say("  ok");
            vga_putc('\n');
        }
        if (!total) say("no vpk packages installed\n");
        return true;
    }
    if (k_streq(c, "rollback")) {
        char sn[32]; int r = vpk_rollback(m, sn, sizeof sn);
        if (r) say("vpkg: no automatic snapshot to roll back to\n");
        else { say("rolled the volume back to "); say(sn); say(" (everything changed since then is undone)\n"); }
        return true;
    }
    if (k_streq(c, "list")) {
        u32 ck = 0; char nm[48], vr[32]; int n = 0;
        while (vpk_list(m, &ck, nm, sizeof nm, vr, sizeof vr)) { if (!n) vga_puts_col("installed .vpk packages:\n", VGA_LIGHT_CYAN, VGA_BLACK); say("  "); say(nm); say(" "); say(vr); vga_putc('\n'); n++; }
        return false;                                                   // the original handler prints the built-in packages
    }
    if (k_streq(c, "install") && argc > 2) {
        bool path = false; for (const char *p = argv[2]; *p; p++) if (*p == '/') path = true;
        size_t l = k_strlen(argv[2]); if (l > 4 && k_streq(argv[2] + l - 4, ".vpk")) path = true;
        if (path) {
            vfs_node_t *n = vfs_resolve(vpkg_cwd(), argv[2]);
            if (!n || !n->on_mfs) { say("vpkg: no such package file: "); say(argv[2]); vga_putc('\n'); return true; }
            char abs[240]; vfs_path(n, abs, sizeof abs);
            install_file(abs, NULL); return true;
        }
        cmd_install_name(argv[2]); return true;
    }
    if (k_streq(c, "remove") && argc > 2) {
        if (!vpk_installed(m, argv[2], NULL, 0)) return false;           // maybe a built-in
        char err[200]; if (vpk_auto_snapshot(m) != 0) say("vpkg: (no rollback snapshot)\n");
        int r = vpk_remove(m, argv[2], err, sizeof err);
        if (r) err_line("remove failed", r, err); else { say("removed "); say(argv[2]); vga_putc('\n'); storage_autosnap_update(); }
        return true;
    }
    return false;
}
