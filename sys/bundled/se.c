// SPDX-License-Identifier: BSD-3-Clause
// se: a small line editor for files on the volume. se /etc/agni/rc.conf  (as root: aegis se /etc/agni/rc.conf, or su first)
#include "../kernel/vga.h"
#include "../kernel/vfs.h"
#include "../kernel/vfs.h"
#include "../kernel/mfsfs.h"
#include "../kernel/string.h"
#include "../kernel/twsh.h"
#include "../kernel/users.h"
#include "../kernel/seedit.h"

static char store[SE_CAP], raw[SE_CAP];

// the shell's rule: built-in entries have no owner and are open, everything else goes by mode bits and the current user
static bool perm(vfs_node_t *n, u32 want) {
    u32 mode, uid, gid, nl; u64 size, mt;
    if (vfs_stat(n, &mode, &uid, &gid, &nl, &size, &mt)) return true;
    return user_may(uid, gid, mode, want);
}

static void err(const char *a, const char *b) { vga_puts_col("se: ", VGA_LIGHT_RED, VGA_BLACK); vga_puts(a); if (b) vga_puts(b); vga_putc('\n'); }

static void put_num(int v, int width) {
    char t[12]; int n = 0; do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    for (int i = n; i < width; i++) vga_putc(' ');
    while (n) vga_putc(t[--n]);
}

static void list(const se_text_t *t, int from, int to) {
    for (int i = from; i <= to; i++) {
        int len; const char *l = se_line(t, i, &len);
        if (!l) break;
        vga_puts_col("", VGA_DARK_GREY, VGA_BLACK);
        put_num(i, 4); vga_puts("  ");
        for (int k = 0; k < len; k++) vga_putc(l[k]);
        vga_putc('\n');
    }
}

static void help(void) {
    vga_puts(
        "  p [N [M]]    list the file, a line, or lines N to M\n"
        "  a TEXT       add a line at the end            i N TEXT   insert TEXT before line N\n"
        "  r N TEXT     replace line N with TEXT         d N        delete line N\n"
        "  w            save    wq  save and quit    q  quit    q!  quit and throw the changes away\n");
}

typedef struct { vfs_node_t *file, *dir; char name[64]; bool ram; int cap; } target_t;

static int save(target_t *g, const se_text_t *t) {
    int r;
    vfs_node_t *f = g->file;
    if (g->ram) {                                                         // no volume mounted: the old fixed RAM buffer
        if (!f && !(f = vfs_mkfile_writable(g->dir, g->name))) return -28;
        if ((size_t)t->len >= f->wcap) return -28;
        k_memcpy(f->wbuf, t->buf, (size_t)t->len + 1);
        g->file = f; return 0;
    }
    if (!f) { if ((r = vfs_create(g->dir, g->name, &f))) goto fail; }
    else if ((r = vfs_truncate(f, 0))) goto fail;
    if (t->len && (r = vfs_write(f, 0, t->buf, (u32)t->len)) < 0) goto fail;
    g->file = f;
    if ((r = vfs_sync())) goto fail;
    return 0;
fail:
    { mfs_t *m = vfs_mfs(); if (m && m->tainted) mfs_abort(m); }         // a half-applied change must not reach the disk
    return r;
}

static void se_run(int argc, char **argv) {
    if (argc != 2) { vga_puts("usage: se <file>      (p lists it, h shows the commands)\n"); return; }
    vfs_node_t *cwd = agni_cwd();
    target_t g; k_memset(&g, 0, sizeof g);
    se_text_t t; se_text_init(&t, store, SE_CAP);
    g.file = vfs_resolve(cwd, argv[1]);
    if (g.file) {
        if (g.file->type != VFS_FILE) { err(argv[1], ": not a file"); return; }
        g.ram = !g.file->on_mfs;
        if (g.ram && !g.file->wbuf) { err(argv[1], ": a built-in file, it cannot be edited"); return; }
        if (!perm(g.file, 4)) { err(argv[1], ": permission denied"); return; }
        if (!perm(g.file, 2)) { err(argv[1], ": you may not write it (as an administrator: aegis se <file>, or su)"); return; }
        int n;
        if (g.ram) { n = (int)k_strlen(g.file->wbuf); k_memcpy(raw, g.file->wbuf, (size_t)n); g.cap = (int)g.file->wcap; }
        else {
            u64 sz = vfs_size(g.file);
            if (sz >= SE_CAP - 2) { err(argv[1], ": too big for se (16 KiB at most)"); return; }
            n = vfs_read(g.file, 0, raw, (u32)sz);
            if (n < 0) { err(argv[1], ": cannot read it"); return; }
        }
        int lr = se_text_load(&t, raw, n);
        if (lr == -2) { err(argv[1], ": not a text file"); return; }
        if (lr < 0) { err(argv[1], ": too big for se"); return; }
    } else {                                                              // a new file: split dir/name
        const char *slash = NULL; for (const char *q = argv[1]; *q; q++) if (*q == '/') slash = q;
        const char *nm = slash ? slash + 1 : argv[1];
        if (!*nm || k_strlen(nm) >= sizeof g.name) { err(argv[1], ": bad file name"); return; }
        k_strcpy(g.name, nm);
        if (slash) { char d[160]; size_t dl = (size_t)(slash - argv[1]); if (dl >= sizeof d) { err(argv[1], ": path too long"); return; }
                     if (dl == 0) k_strcpy(d, "/"); else { k_memcpy(d, argv[1], dl); d[dl] = 0; } g.dir = vfs_resolve(cwd, d); }
        else g.dir = cwd;
        if (!g.dir || g.dir->type != VFS_DIR) { err(argv[1], ": no such directory"); return; }
        if (!perm(g.dir, 2)) { err(argv[1], ": permission denied (as an administrator: aegis se <file>, or su)"); return; }
        g.ram = !vfs_is_persistent(g.dir);
    }

    vga_puts_col("se: ", VGA_LIGHT_CYAN, VGA_BLACK); vga_puts(argv[1]); vga_puts(g.file ? "  " : "  (new file)  ");
    put_num(se_lines(&t), 0); vga_puts(" lines, "); put_num(t.len, 0); vga_puts(" bytes   h for help\n");
    int nl = se_lines(&t);
    if (nl > 0 && nl <= vga_rows() - 6) list(&t, 1, nl);

    char line[200];
    for (;;) {
        vga_puts_col(t.dirty ? "se*> " : "se> ", VGA_LIGHT_CYAN, VGA_BLACK);
        agni_readline(line, sizeof line);
        se_cmd_t c = se_exec(&t, line);
        switch (c.act) {
            case SE_NOP: break;
            case SE_LIST: list(&t, c.from, c.to); break;
            case SE_HELP: help(); break;
            case SE_ERR: err(c.msg, 0); break;
            case SE_QUIT: return;
            case SE_SAVE: case SE_SAVEQUIT: {
                int r = save(&g, &t);
                if (r) { err("could not save, error ", 0); put_num(-r, 0); vga_putc('\n'); break; }
                t.dirty = 0; vga_puts("saved "); put_num(t.len, 0); vga_puts(" bytes\n");
                if (c.act == SE_SAVEQUIT) return;
                break;
            }
        }
    }
}

void se_register(void) {
    vfs_mkprogram(vfs_dir_bin, "se", se_run);                 // part of the base system, not a package
}
