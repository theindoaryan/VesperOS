// SPDX-License-Identifier: BSD-3-Clause
/* Host tests for the VFS <-> MFS integration (kernel/vfs.c) and init's persisted service list (kernel/init.c). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../drivers/blk.h"
#include "../kernel/mfsfs.h"
#include "../kernel/vfs.h"
#include "../kernel/init.h"
#include "../kernel/services.h"
#include "../kernel/rc_template.h"
#include "../kernel/rcconf.h"

static int n_pass, n_fail;
static void check(int ok, const char *w, int line) { if (ok) n_pass++; else { n_fail++; printf("  FAIL (line %d): %s\n", line, w); } }
#define CHECK(c) check((c), #c, __LINE__)

u32 net_time_ms(void) { return 0; }
void dbg_puts(const char *s) { (void)s; }
u32 df_test_entropy(void) { static u32 c = 7; return c++ * 2654435761u; }
/* stubs for the screen (init.c prints boot lines) */
void vga_puts(const char *s) { (void)s; }
void vga_putc(char c) { (void)c; }
void vga_puts_col(const char *s, unsigned char f, unsigned char b) { (void)s; (void)f; (void)b; }

typedef struct { u8 *mem; } ram_t;
static int rr(blk_dev_t *d, u64 l, u32 n, void *b) { memcpy(b, ((ram_t *)d->priv)->mem + l * 512, (size_t)n * 512); return 0; }
static int rw(blk_dev_t *d, u64 l, u32 n, const void *b) { memcpy(((ram_t *)d->priv)->mem + l * 512, b, (size_t)n * 512); return 0; }
static mfs_t V; static u8 bm[MFS_BITMAP_BYTES];

/* ---- services + the "storage_*" calls init.c uses, backed directly by the volume */
void agni_rc_step(const char *what, int ok, const char *detail) { (void)what; (void)ok; (void)detail; }
void agni_boot_line(const char *msg, int status) { (void)msg; (void)status; }
int storage_file_read(const char *path, char *buf, int max) {
    u32 ino; int r = mfs_resolve(&V, 1, path, true, &ino); if (r) return r;
    r = mfs_read(&V, ino, 0, buf, (u32)(max - 1)); if (r >= 0) buf[r] = 0; return r;
}
int storage_file_write(const char *path, const char *text) {
    u32 dir, ino; char name[MFS_NAME_MAX + 1];
    int r = mfs_resolve_parent(&V, 1, path, &dir, name); if (r) return r;
    r = mfs_lookup(&V, dir, name, &ino); if (r == MFS_ENOENT) r = mfs_create(&V, dir, name, 0644, 0, 0, &ino); if (r) return r;
    if ((r = mfs_truncate(&V, ino, 0))) return r;
    if (*text && (r = mfs_write(&V, ino, 0, text, (u32)strlen(text))) < 0) return r;
    return mfs_commit(&V);
}
#include "storage_stubs.h"
static int started_a, started_b, fail_c;
static int sa(void) { started_a++; return 0; } static void xa(void) { started_a = 0; }
static int sb(void) { started_b++; return 0; } static void xb(void) { started_b = 0; }
static int sc(void) { return fail_c ? -1 : 0; } static void xc(void) { }

int main(void) {
    ram_t r; r.mem = calloc(16384, 512);
    blk_dev_t d; memset(&d, 0, sizeof d); strcpy(d.name, "ram"); d.sectors = 16384; d.sector_size = 512; d.read = rr; d.write = rw; d.priv = &r;
    CHECK(mfs_format(&V, &d, 0, d.sectors, "t", bm, NULL) == 0 && mfs_make_skeleton(&V) == 0);

    printf("[vfs over mfs]\n");
    vfs_init();
    vfs_mount_mfs(vfs_root(), &V);                                            /* the volume is the root filesystem */
    CHECK(vfs_root()->union_dir && vfs_mfs() == &V);
    CHECK(vfs_find_child(vfs_root(), "bin")->union_dir && vfs_find_child(vfs_root(), "etc")->union_dir);   /* built-in dirs merged with the volume's */
    vfs_node_t *op = vfs_resolve(vfs_root(), "/var/cache/vpkg");
    CHECK(op && op->type == VFS_DIR && op->on_mfs);                           /* the path from the feature request resolves */
    char p[128]; vfs_path(op, p, sizeof p); CHECK(!strcmp(p, "/var/cache/vpkg"));
    CHECK(vfs_resolve(op, "../../../usr/local/bin") && vfs_resolve(op, "../../../usr/local/bin")->on_mfs);
    CHECK(vfs_resolve(op, "/etc/motd") && !vfs_resolve(op, "/etc/motd")->on_mfs);   /* back out to the RAM tree */
    CHECK(vfs_resolve(op, "/nope") == NULL && vfs_resolve(op, "/var/cache/vpkg/x/y") == NULL);
    CHECK(vfs_resolve(vfs_root(), "/root/..") == vfs_root());

    vfs_node_t *f = NULL;
    CHECK(vfs_create(op, "btop.vport", &f) == 0 && f && f->type == VFS_FILE);
    CHECK(vfs_create(op, "btop.vport", NULL) == MFS_EEXIST);
    char txt[] = "name=btop\nsource=https://example.invalid/btop.tar.gz\n"; char rd[128];
    CHECK(vfs_write(f, 0, txt, (u32)strlen(txt)) == (int)strlen(txt));
    CHECK(vfs_size(f) == strlen(txt) && vfs_read(f, 5, rd, 4) == 4 && !memcmp(rd, "btop", 4));
    CHECK(vfs_find_child(op, "btop.vport") == f);                             /* same inode -> same cached node */
    u32 ck = 0, n = 0; char nm[VFS_MAX_NAME]; vfs_type_t t;
    while (vfs_readdir(op, &ck, nm, sizeof nm, &t)) { n++; CHECK(!strcmp(nm, "btop.vport")); }
    CHECK(n == 1);
    /* legacy directories enumerate through the same call */
    ck = 0; n = 0; while (vfs_readdir(vfs_root(), &ck, nm, sizeof nm, &t)) n++;
    CHECK(n >= 5);
    /* union semantics: built-ins are visible and protected, the volume is writable next to them */
    static void (*noop)(int, char **) = NULL; (void)noop;
    vfs_node_t *bin = vfs_find_child(vfs_root(), "bin"); vfs_node_t *app = vfs_mkprogram(bin, "chronos", (void (*)(int, char **))0x1);   /* a built-in app, as vpkg/boot would add */
    CHECK(vfs_create(vfs_root(), "bin", NULL) == MFS_EEXIST);                  /* a built-in name cannot be shadowed */
    CHECK(vfs_remove(vfs_root(), "bin") < 0);                                   /* nor removed: it is not on the volume */
    CHECK(app != NULL && vfs_remove(bin, app->name) == -30);                  /* removing a built-in program is refused */
    vfs_node_t *btop; CHECK(vfs_create(bin, "btop", &btop) == 0 && btop->on_mfs);   /* a "package binary" lands on the volume */
    CHECK(vfs_find_child(bin, "btop") == btop && (!app || vfs_find_child(bin, app->name) == app));
    { u32 ck2 = 0, nb = 0, nprog = 0, nbtop = 0; char nn[VFS_MAX_NAME]; vfs_type_t tt;
      while (vfs_readdir(bin, &ck2, nn, sizeof nn, &tt)) { nb++; if (tt == VFS_PROGRAM) nprog++; if (!strcmp(nn, "btop")) nbtop++; }
      CHECK(nprog > 0 && nbtop == 1 && nb == (u32)bin->child_count + 1); }       /* built-ins first, then the volume's, no duplicates */
    CHECK(vfs_create(vfs_root(), "x", NULL) == 0 && vfs_remove(vfs_root(), "x") == 0);   /* the root itself is writable */
    /* many files: far beyond the legacy 24-children limit */
    char fn[32]; int made = 0;
    for (int i = 0; i < 300; i++) { snprintf(fn, sizeof fn, "pkg-%03d", i); if (vfs_create(op, fn, NULL) == 0) made++; }
    CHECK(made == 300);
    ck = 0; n = 0; while (vfs_readdir(op, &ck, nm, sizeof nm, &t)) n++;
    CHECK(n == 301);
    CHECK(vfs_mkdir_on_mfs(op, "src", NULL) == 0 && vfs_rename(op, "btop.vport", vfs_resolve(op, "src"), "btop.vport") == 0);
    CHECK(vfs_resolve(op, "src/btop.vport") != NULL && vfs_find_child(op, "btop.vport") == NULL);
    CHECK(vfs_symlink_on_mfs(op, "latest", "src/btop.vport") == 0);
    vfs_node_t *ln = vfs_find_child(op, "latest"); CHECK(ln == vfs_resolve(op, "src/btop.vport"));   /* symlinks are followed */
    CHECK(vfs_remove(op, "src") == MFS_ENOTEMPTY);
    CHECK(vfs_remove(op, "latest") == 0 && vfs_find_child(op, "latest") == NULL);
    u32 mode, uid, gid, nl; u64 sz, mt;
    CHECK(vfs_stat(f, &mode, &uid, &gid, &nl, &sz, &mt) == 0 && sz == strlen(txt) && (mode & 07777) == 0644);
    CHECK(vfs_sync() == 0);

    printf("[init: agni enable]\n");
    services_init();
    services_register("svc-a", "a", sa, xa, false);
    services_register("svc-b", "b", sb, xb, false);
    services_register("svc-c", "c", sc, xc, false);
    CHECK(init_enable("nope") == INIT_UNKNOWN);
    CHECK(init_enable("svc-a") == INIT_ENABLED && started_a == 1 && init_is_enabled("svc-a"));
    CHECK(init_enable("svc-a") == INIT_ALREADY && started_a == 1);
    CHECK(init_enable("svc-b") == INIT_ENABLED && init_is_enabled("svc-b"));
    fail_c = 1; CHECK(init_enable("svc-c") == INIT_START_FAILED && init_is_enabled("svc-c"));   /* recorded even if it fails now */
    CHECK(init_disable("svc-c") == 1 && !init_is_enabled("svc-c"));
    CHECK(init_disable("svc-c") == 0 && init_disable("nope") == -1);
    /* "reboot": volume remounted, services re-created in the stopped state, init_boot starts what was enabled */
    CHECK(mfs_unmount(&V) == 0 && mfs_mount(&V, &d, 0, d.sectors, bm, NULL) == 0);
    services_init();
    started_a = started_b = 0;
    services_register("svc-a", "a", sa, xa, false); services_register("svc-b", "b", sb, xb, false); services_register("svc-c", "c", sc, xc, false);
    CHECK(started_a == 0);
    init_boot();
    CHECK(started_a == 1 && started_b == 1);
    CHECK(init_is_enabled("svc-a") && init_is_enabled("svc-b") && !init_is_enabled("svc-c"));
    CHECK(init_disable("svc-a") == 1 && started_a == 0 && !init_is_enabled("svc-a") && init_is_enabled("svc-b"));

    printf("[init: /etc/agni/rc.conf]\n");
    {
        // fresh boot, no config file: defaults + the /var/lib/agni/enabled/ directory, exactly as before
        char probe[8];
        CHECK(storage_file_read(AGNI_RC_PATH, probe, sizeof probe) >= 0);                     // new volumes start with the settings file, active
        { u32 dir, ino; char nm[MFS_NAME_MAX + 1]; mfs_resolve_parent(&V, 1, AGNI_RC_PATH, &dir, nm); mfs_lookup(&V, dir, nm, &ino); mfs_unlink(&V, dir, nm); }
        CHECK(storage_file_read(AGNI_RC_PATH, probe, sizeof probe) < 0);                      // volumes made before this release have no file at all
        init_disable("svc-b");                                                                 // start from an empty /var/lib/agni/enabled/ directory
        services_init(); started_a = started_b = 0;
        services_register("svc-a", "a", sa, xa, false); services_register("svc-b", "b", sb, xb, false); services_register("svc-c", "c", sc, xc, false);
        services_set_default_on("svc-b", true);
        init_config_load();
        CHECK(!init_config_present() && init_config_count() == 0 && init_conf_get("hostname") == NULL);
        CHECK(init_conf_bool("boot_wait_network", true) == true);
        init_src_t src;
        CHECK(init_wanted("svc-b", true, &src) && src == INIT_SRC_DEFAULT);
        CHECK(!init_wanted("xhci", false, &src) && src == INIT_SRC_DEFAULT);
        init_boot();
        CHECK(started_a == 0 && started_b == 1);                                               // svc-b is on by default, nothing is listed

        // a config file takes over
        const char *rc =
            "# test config\n"
            "hostname=\"testbox\"\n"
            "svc_b_enable_init=\"FALSE\"\n"                                                   // '-' written as '_', switches a default-on service off
            "svc_a_enable=\"YES\"\n"                                                          // FreeBSD-style alias, switches an off service on
            "svc_c_enable_init=\"maybe\"\n"                                                   // not a boolean: warned about and ignored
            "xhci_enable_init=\"NO\"\n"
            "typo_enable_init=\"TRUE\"\n";
        CHECK(storage_file_write(AGNI_RC_PATH, rc) == 0);
        init_enable("svc-c");                                                                  // listed in /var/lib/agni/enabled/ ...
        started_a = started_b = 0;
        service_stop("svc-a"); service_stop("svc-b");
        init_config_load();
        CHECK(init_config_present() && init_config_count() == 6 && init_config_warnings() == 1);
        CHECK(!strcmp(init_conf_get("hostname"), "testbox"));
        CHECK(!init_wanted("svc-b", true, &src) && src == INIT_SRC_RCCONF);                    // file beats the default
        CHECK(init_wanted("svc-a", false, &src) && src == INIT_SRC_RCCONF);                    // ... and turns things on
        CHECK(!init_wanted("xhci", true, &src) && src == INIT_SRC_RCCONF);
        CHECK(init_wanted("svc-c", false, &src) && src == INIT_SRC_LIST);                      // bad value ignored, the list still applies
        init_boot();
        CHECK(started_a == 1 && started_b == 0);
        init_disable("svc-c");
        // the file beats the list too
        CHECK(storage_file_write(AGNI_RC_PATH, "svc_a_enable_init=\"FALSE\"\n") == 0);
        init_enable("svc-a"); service_stop("svc-a"); started_a = 0;
        init_config_load();
        CHECK(init_is_enabled("svc-a") && !init_wanted("svc-a", true, &src) && src == INIT_SRC_RCCONF);
        init_boot();
        CHECK(started_a == 0);
        init_disable("svc-a");

        // template: creating it is explicit, never overwrites, and it changes nothing until a line is uncommented
        CHECK(storage_file_write(AGNI_RC_PATH, "x=\"1\"\n") == 0 && init_config_create("x") == 0);   // has a setting: left alone
        { u32 tmpi; CHECK(mfs_resolve(&V, 1, "/etc/agni/rc.conf", false, &tmpi) == 0); }
        { u32 dir, ino; char nm[MFS_NAME_MAX + 1]; mfs_resolve_parent(&V, 1, AGNI_RC_PATH, &dir, nm); mfs_lookup(&V, dir, nm, &ino); mfs_unlink(&V, dir, nm); }
        CHECK(init_config_create("labbox") == 1);
        init_config_load();
        CHECK(init_config_present() && init_config_count() == 7 && init_config_warnings() == 0);     // the settings are active, nothing hides behind a '#'
        CHECK(!strcmp(init_conf_get("hostname"), "labbox"));
        CHECK(init_conf_bool("boot_wait_network", false) && init_conf_bool("hespernetd_enable_init", false) && init_conf_bool("xhci_enable_init", false));
        rc_conf_t t;
        { char txt[2048]; CHECK(storage_file_read(AGNI_RC_PATH, txt, sizeof txt) > 0); rc_parse(&t, txt, NULL); }
        CHECK(t.warnings == 0 && t.n == 7 && rc_find(&t, "hostname") && rc_find_enable(&t, "xhci") && rc_find(&t, "boot_wait_network"));
        // an old volume: a file that is all comments gets rewritten, the name is kept
        CHECK(storage_file_write(AGNI_RC_PATH, "# old template\n#hostname=\"x\"\n#xhci_enable_init=\"TRUE\"\n") == 0);
        init_config_load();
        CHECK(init_config_present() && init_config_count() == 0);
        CHECK(init_config_create("oldbox") == 2);
        init_config_load();
        CHECK(init_config_count() == 7 && !strcmp(init_conf_get("hostname"), "oldbox"));
        CHECK(!agni_hostname_ok("bad name") && !agni_hostname_ok("") && !agni_hostname_ok("-x") && agni_hostname_ok("my-pc.lan"));
        CHECK(storage_file_write(AGNI_RC_PATH, "hostname=\"x\"\n") == 0);
        {   char out[AGNI_RC_MAX]; agni_rc_render(out, sizeof out, "bad name"); CHECK(strstr(out, "hostname=\"vesperos1\"") != NULL); }  // invalid -> default
        CHECK(rc_bool(rc_find_enable(&t, "hespernetd")->val) == 1 && rc_bool(rc_find_enable(&t, "usb_uhci")->val) == 1);   // the shown defaults are the real defaults
    }
    CHECK(mfs_check(&V) == 0);
    free(r.mem);
    printf("\n%d checks passed, %d failed\n", n_pass, n_fail);
    return n_fail ? 1 : 0;
}
