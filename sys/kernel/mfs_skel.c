// SPDX-License-Identifier: BSD-3-Clause
// the directory tree and the first files of a new volume. The tree follows hier(7); on every boot the same function makes whatever a
// volume made by an older release is missing (a directory or file that exists is left alone, except the manual pages, see below)
#include "../include/version.h"
#include "mfsfs.h"
#include "string.h"
#include "rc_template.h"
#include "etc_templates.h"
#include "mfs_autosnap.h"
#include "users.h"
#include "aegis.h"
#include "man.h"

extern const unsigned char userprog_hello[] __attribute__((weak));       // kernel/userprog_hello.c; absent in host tests that do not link it
extern const unsigned int userprog_hello_len __attribute__((weak));
extern const man_page_t man_pages[] __attribute__((weak));               // kernel/manpages_data.c; absent in host tests that do not link it
extern const int man_page_count __attribute__((weak));

typedef struct { const char *path; u32 mode; } skel_dir_t;
static const skel_dir_t skel_dirs[] = {
    { "bin", 0755 }, { "boot", 0755 }, { "boot/vesperkrnl", 0755 }, { "dev", 0755 },
    { "etc", 0755 }, { "etc/agni", 0755 },
    { "home", 0755 },
    { "lib", 0755 }, { "lib/modules", 0755 }, { "lib/modules/aether", 0755 }, { "lib/firmware", 0755 }, { "lib64", 0755 },
    { "media", 0755 }, { "mnt", 0755 }, { "opt", 0755 },
    { "proc", 0555 }, { "root", 0700 },
    { "run", 0755 }, { "run/agni", 0755 },
    { "sbin", 0755 }, { "services", 0755 }, { "sys", 0555 }, { "tmp", 01777 },
    { "usr", 0755 }, { "usr/bin", 0755 }, { "usr/include", 0755 }, { "usr/lib", 0755 }, { "usr/libexec", 0755 }, { "usr/sbin", 0755 },
    { "usr/share", 0755 }, { "usr/share/man", 0755 }, { "usr/share/man/man1", 0755 }, { "usr/share/man/man5", 0755 },
    { "usr/share/man/man7", 0755 }, { "usr/share/man/man8", 0755 },
    { "usr/local", 0755 }, { "usr/local/bin", 0755 }, { "usr/local/lib", 0755 }, { "usr/local/share", 0755 },
    { "var", 0755 }, { "var/cache", 0755 }, { "var/cache/vpkg", 0755 },
    { "var/lib", 0755 }, { "var/lib/agni", 0755 }, { "var/lib/agni/enabled", 0755 }, { "var/lib/vpkg", 0755 }, { "var/lib/vpkg/db", 0755 },
    { "var/log", 0755 }, { "var/log/agni", 0755 }, { "var/spool", 0755 }, { "var/tmp", 01777 },
    { "volumes", 0755 }, { "volumes/system", 0755 }, { "volumes/system/.snapshots", 0555 },
    { "volumes/data", 0755 }, { "volumes/data/.snapshots", 0555 },
    { "volumes/archive", 0755 }, { "volumes/archive/.snapshots", 0555 }, { "volumes/snapshots", 0755 },
};
#define NSKEL_DIRS ((int)(sizeof skel_dirs / sizeof skel_dirs[0]))

// "a/b/c" below the root, every component made if missing; the last directory's inode comes back in *out (may be NULL)
static int mkpath(mfs_t *m, const char *path, u32 mode, u32 *out) {
    u32 dir = MFS_ROOT_INO;
    const char *p = path;
    for (;;) {
        char comp[MFS_NAME_MAX + 1]; size_t n = 0;
        while (p[n] && p[n] != '/') n++;
        if (n == 0 || n > MFS_NAME_MAX) return MFS_EINVAL;
        k_memcpy(comp, p, n); comp[n] = 0; p += n;
        bool last = (*p == 0);
        u32 ino; int r = mfs_lookup(m, dir, comp, &ino);
        if (r == MFS_ENOENT) r = mfs_mkdir(m, dir, comp, last ? mode : 0755, 0, 0, &ino);
        if (r) return r;
        dir = ino;
        if (last) break;
        p++;
    }
    if (out) *out = dir;
    return 0;
}

// a file made only if it is missing. Returns 1 made, 0 was there, <0 error
static int put_new(mfs_t *m, const char *dirpath, const char *name, u32 mode, const void *data, u32 len) {
    u32 dir, f; int r;
    if (!*dirpath) dir = MFS_ROOT_INO;
    else if ((r = mkpath(m, dirpath, 0755, &dir))) return r;
    r = mfs_create(m, dir, name, mode, 0, 0, &f);
    if (r == MFS_EEXIST) return 0;
    if (r) return r;
    if (len && (r = mfs_write(m, f, 0, data, len)) < 0) return r;
    return 1;
}

static bool same(const char *a, const char *b, u32 n) { for (u32 i = 0; i < n; i++) if (a[i] != b[i]) return false; return true; }

// the manual pages belong to the system, not to the user: a page is rewritten when the text in this kernel differs from the file
static int put_man_page(mfs_t *m, const man_page_t *pg) {
    static char buf[6144];
    char dir[24] = "usr/share/man/man?", fname[96];
    dir[sizeof "usr/share/man/man" - 1] = pg->section;
    u32 o = 0;
    char sec[2] = { pg->section, 0 };
    const char *parts[7] = { pg->name, "(", sec, ") - ", pg->summary, "\n\n", pg->text };
    for (int i = 0; i < 7; i++) for (const char *s = parts[i]; *s && o + 1 < sizeof buf; s++) buf[o++] = *s;
    { size_t nl = k_strlen(pg->name); if (nl > sizeof fname - 4) nl = sizeof fname - 4; k_memcpy(fname, pg->name, nl); fname[nl] = '.'; fname[nl + 1] = pg->section; fname[nl + 2] = 0; }
    u32 d, f; int r;
    if ((r = mkpath(m, dir, 0755, &d))) return r;
    r = mfs_lookup(m, d, fname, &f);
    if (r == 0) {
        static char cur[6144]; mfs_stat_t st;
        if (mfs_stat(m, f, &st) == 0 && st.size == o && mfs_read(m, f, 0, cur, o) == (int)o && same(cur, buf, o)) return 0;
        if ((r = mfs_truncate(m, f, 0))) return r;
    } else if (r == MFS_ENOENT) {
        if ((r = mfs_create(m, d, fname, 0444, 0, 0, &f))) return r;
    } else return r;
    r = mfs_write(m, f, 0, buf, o);
    return r < 0 ? r : 1;
}

// everything except accounts: safe to run on every boot
int mfs_ensure_hierarchy(mfs_t *m, const char *hostname, const char *timezone) {
    int r;
    for (int i = 0; i < NSKEL_DIRS; i++) {
        u32 ino;
        if ((r = mkpath(m, skel_dirs[i].path, skel_dirs[i].mode, &ino))) return r;
    }
    char hn[64]; size_t hl;
    k_strcpy(hn, (hostname && agni_hostname_ok(hostname)) ? hostname : AGNI_DEFAULT_HOSTNAME); k_strcat(hn, "\n"); hl = k_strlen(hn);
    if ((r = put_new(m, "etc", "hostname", 0644, hn, (u32)hl)) < 0) return r;
    {   static char rc[AGNI_RC_MAX]; size_t n = agni_rc_render(rc, sizeof rc, hostname);
        if ((r = put_new(m, "etc/agni", "rc.conf", 0644, rc, (u32)n)) < 0) return r; }
    if ((r = put_new(m, "etc/agni", "modules.conf", 0644, etc_modules_conf, sizeof etc_modules_conf - 1)) < 0) return r;
    if ((r = put_new(m, "etc/agni", "services.conf", 0644, etc_services_conf, sizeof etc_services_conf - 1)) < 0) return r;
    if ((r = put_new(m, "etc", "ttys", 0644, etc_ttys, sizeof etc_ttys - 1)) < 0) return r;
    if ((r = put_new(m, "etc", "fstab", 0644, etc_fstab, sizeof etc_fstab - 1)) < 0) return r;
    if ((r = put_new(m, "services", "hespernetd.service", 0644, svc_hespernetd, sizeof svc_hespernetd - 1)) < 0) return r;
    {   char tz[64]; tz[0] = 0; if (timezone && timezone[0] && k_strlen(timezone) < 60) k_strcpy(tz, timezone); else k_strcpy(tz, "UTC"); k_strcat(tz, "\n");
        if ((r = put_new(m, "etc", "timezone", 0644, tz, (u32)k_strlen(tz))) < 0) return r; }
    if ((r = put_new(m, "boot/vesperkrnl", "MFS.conf", 0644, mfs_snap_default_conf, sizeof mfs_snap_default_conf - 1)) < 0) return r;
    if (&userprog_hello_len && userprog_hello_len && (r = put_new(m, "usr/bin", "hello", 0755, userprog_hello, userprog_hello_len)) < 0) return r;
    {   // a home directory is not empty: a README that says where things are, owned by the directory's owner. Never replaced once it exists.
        static const char home_readme[] =
            "Welcome. This is your home directory.\n\n"
            "  ls /          the top of the file system (try ls -a here to see hidden files)\n"
            "  man hier      what every directory is for\n"
            "  man agni      starting and stopping services\n"
            "  man vpkg      installing programs\n"
            "  help          the shell's own commands\n";
        u32 root_dir, home, ck = 0; mfs_dirent_t e;
        if (mkpath(m, "root", 0700, &root_dir) == 0) { u32 f; if (mfs_create(m, root_dir, "README", 0644, 0, 0, &f) == 0) mfs_write(m, f, 0, home_readme, sizeof home_readme - 1); }
        if (mkpath(m, "home", 0755, &home) == 0)
            while (mfs_readdir(m, home, &ck, &e) > 0) {
                mfs_stat_t st; u32 f;
                if (e.type != 4 || e.name[0] == '.' || mfs_stat(m, e.ino, &st)) continue;
                if (mfs_create(m, e.ino, "README", 0644, st.uid, st.gid, &f) == 0) mfs_write(m, f, 0, home_readme, sizeof home_readme - 1);
            }
    }
    if (&man_page_count && man_page_count > 0) for (int i = 0; i < man_page_count; i++) if ((r = put_man_page(m, &man_pages[i])) < 0) return r;
    return 0;
}

int mfs_make_skeleton_full(mfs_t *m, const char *hostname, const char *timezone, const acct_db_t *db) {
    int r;
    static acct_db_t dflt; if (!db) { acct_defaults(&dflt); db = &dflt; }          // static: a big structure, the kernel stack is small
    if ((r = mfs_ensure_hierarchy(m, hostname, timezone))) return r;
    {   // accounts: the files are text, shadow is for root only
        static char pw[2048], gr[1024], sh[2048];
        u32 npw = acct_render_passwd(db, pw, sizeof pw), ngr = acct_render_group(db, gr, sizeof gr), nsh = acct_render_shadow(db, sh, sizeof sh);
        struct { const char *n; u32 mode; const char *d; u32 len; } files[] = {
            { "passwd", 0644, pw, npw }, { "group", 0644, gr, ngr }, { "shadow", 0600, sh, nsh },
            { "aegis.conf", 0644, aegis_default_conf, (u32)k_strlen(aegis_default_conf) } };
        for (unsigned i = 0; i < sizeof files / sizeof *files; i++)
            if ((r = put_new(m, "etc", files[i].n, files[i].mode, files[i].d, files[i].len)) < 0) return r;
        u32 home, x;
        if ((r = mkpath(m, "home", 0755, &home))) return r;
        for (int i = 0; i < db->nusers; i++) {                                    // /home/<user>, private to its owner
            if (db->users[i].uid == UID_ROOT || k_strncmp(db->users[i].home, "/home/", 6)) continue;
            r = mfs_mkdir(m, home, db->users[i].home + 6, 0700, db->users[i].uid, db->users[i].gid, &x);
            if (r && r != MFS_EEXIST) return r;
        }
    }
    static const char readme[] =
        VESPER_OS_FULLNAME " (" VESPER_CODENAME "): this volume is MFS, the Mystical File System (copy-on-write, checksummed, snapshots), mounted at /.\n"
        "The layout is described in hier(7). Packages installed with vpkg(1) keep their records in /var/lib/vpkg.\n"
        "Try:  man vesperos     man hier     man agni     mfs info | mfs snap before | mfs snaps | mfs rollback before\n";
    if ((r = put_new(m, "", "README", 0644, readme, sizeof readme - 1)) < 0) return r;
    return mfs_commit(m);
}

int mfs_make_skeleton_acct(mfs_t *m, const char *hostname, const acct_db_t *db) { return mfs_make_skeleton_full(m, hostname, NULL, db); }
int mfs_make_skeleton_host(mfs_t *m, const char *hostname) { return mfs_make_skeleton_acct(m, hostname, NULL); }
int mfs_make_skeleton(mfs_t *m) { return mfs_make_skeleton_acct(m, NULL, NULL); }
