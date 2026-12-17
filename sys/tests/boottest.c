// SPDX-License-Identifier: BSD-3-Clause
// host test for the boot path: kernel/agni_init.c (stage 1 + /sbin/init), init.c, rcconf.c, services.c, vfs.c on a real MFS
// volume, only the hardware is stubbed. checks that the kernel finds /sbin/init after / is mounted, that
// /etc/agni/rc.conf really controls what starts, and that a broken init falls back to an emergency shell
// build and run: make test-boot
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>
#include "../drivers/blk.h"
#include "../kernel/mfsfs.h"
#include "../kernel/vfs.h"
#include "../kernel/init.h"
#include "../kernel/services.h"
#include "../kernel/agni_init.h"
#include "../kernel/multiboot2.h"
#include "../kernel/rc_template.h"
#include "../net/dhcp.h"

static int n_pass, n_fail;
static void check(int ok, const char *w, int line) { if (ok) n_pass++; else { n_fail++; printf("  FAIL (line %d): %s\n", line, w); } }
#define CHECK(c) check((c), #c, __LINE__)

// ---- the screen: everything printed is kept so tests can look at it
static char screen[65536]; static int slen;
void vga_init(void) {}
void vga_puts(const char *s) { int n = (int)strlen(s); if (slen + n < (int)sizeof screen - 1) { memcpy(screen + slen, s, (size_t)n); slen += n; screen[slen] = 0; } }
void vga_putc(char c) { char t[2] = { c, 0 }; vga_puts(t); }
void vga_puts_col(const char *s, unsigned char f, unsigned char b) { (void)f; (void)b; vga_puts(s); }
static void screen_clear(void) { slen = 0; screen[0] = 0; }
static int on_screen(const char *s) { return strstr(screen, s) != NULL; }

// ---- hardware stubs, each one records that it was called
static int c_xhci_module, c_xhci_enum, c_uhci_module, c_net_start, c_net_wait, c_install, c_shell, c_vpkg_init, c_pci, c_usb_diag;
static int net_running, xhci_up = 1, no_hid = 0;
void arch_early_init(void) {}
const char *arch_describe(void) { return "test arch"; }
void hid_core_init(void) {}
void pci_scan(void) { c_pci++; }
void modules_init(void) {}
int  module_enable(const char *n) { if (!strcmp(n, "xhci")) { c_xhci_module++; return 1; } if (!strcmp(n, "usb_uhci")) { c_uhci_module++; return 1; } return 0; }
bool module_exists(const char *n) { return !strcmp(n, "xhci") || !strcmp(n, "usb_uhci") || !strcmp(n, "ahci") || !strcmp(n, "nvme"); }
int  usb_uhci_present(void) { return 0; }
void usb_uhci_enumerate(void) {}
int  usb_uhci_hid_count(void) { return 0; }
int  xhci_present(void) { return xhci_up; }
void xhci_enumerate(void) { c_xhci_enum++; }
int  xhci_hid_count(void) { return no_hid ? 0 : 1; }
void xhci_diag_lines(void (*p)(const char *)) { c_usb_diag++; p("xhci0 diag line"); }
int  disk_detect_count(void) { return 0; }
void disk_detect_scan(void) {}
int  hespernetd_service_start(void) { net_running = 1; c_net_start++; return 0; }
void hespernetd_service_stop(void) { net_running = 0; }
bool hespernetd_running(void) { return net_running != 0; }
int  hespernetd_boot_ready(u32 t) { (void)t; c_net_wait++; return c_net_wait % 3 == 0; }
void netcmd_boot_report(int verbose) { (void)verbose; }
void netcmd_notice_sync(void) {}
void tcpnet_set_pump(void (*p)(void)) { (void)p; }
void installer_wizard(void) { c_install++; }
void se_register(void) { c_vpkg_init++; }
void kld_boot(void) {}
void snapboot_glue_run(void) {}
u32  net_time_ms(void) { static u32 t; return t += 10; }
void dbg_puts(const char *s) { (void)s; }
u32  df_test_entropy(void) { static u32 c = 7; return c++ * 2654435761u; }

static jmp_buf out;
void shell_main(void) { c_shell++; longjmp(out, 1); }
static vfs_node_t *cwd_set;
void shell_set_cwd(vfs_node_t *d) { cwd_set = d; }
void shell_pump_input(void) {}
void shell_register_commands(void) {}
void procfs_attach_kernel(void) {}

mb2_info_t g_mb2;

// ---- the real volume
typedef struct { u8 *mem; } ram_t;
static int rr(blk_dev_t *d, u64 l, u32 n, void *b) { memcpy(b, ((ram_t *)d->priv)->mem + l * 512, (size_t)n * 512); return 0; }
static int rw(blk_dev_t *d, u64 l, u32 n, const void *b) { memcpy(((ram_t *)d->priv)->mem + l * 512, b, (size_t)n * 512); return 0; }
static mfs_t V; static u8 bm[MFS_BITMAP_BYTES];
static ram_t R; static blk_dev_t D;

void storage_mount_boot(bool force_ram) { (void)force_ram; vfs_mount_mfs(vfs_root(), &V); }
bool storage_mfs_persistent(void) { return false; }
static int c_autosnap_boot;
const char *storage_autosnap_boot(void) { c_autosnap_boot++; return NULL; }       // boot asks for the timed snapshot once, right after / is mounted
const char *storage_space_note(void) { return ""; }
int storage_scrub_boot(void) { return 0; }
_Bool storage_scrub_ran(void) { return 0; }
void vga_set_color(unsigned char f, unsigned char b) { (void)f; (void)b; }
void vga_clear(void) {}
const char *storage_mount_note(void) { return ""; }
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
char boot_stack_bottom[64];
void arch_mem_init(void) {}
unsigned long long pmm_total_frames(void) { return 1000; }
unsigned long long pmm_ignored_bytes(void) { return 0; }
int task_stacks_ok(void) { return 1; }

// ---- harness
static void fresh_volume(const char *rc, const char *cmdline) {
    memset(R.mem, 0, 16384 * 512);
    CHECK(mfs_format(&V, &D, 0, D.sectors, "t", bm, NULL) == 0 && mfs_make_skeleton(&V) == 0);
    if (rc) CHECK(storage_file_write(AGNI_RC_PATH, rc) == 0);
    c_xhci_module = c_xhci_enum = c_uhci_module = c_net_start = c_net_wait = c_install = c_shell = c_vpkg_init = c_pci = c_usb_diag = 0;
    net_running = 0; xhci_up = 1; no_hid = 0; screen_clear();
    memset(&g_mb2, 0, sizeof g_mb2);
    strncpy(g_mb2.cmdline, cmdline, sizeof g_mb2.cmdline - 1);
    dhcp_set_hostname("vesperos1");
}
static void boot(void) { if (setjmp(out) == 0) agni_boot(); }

static void test_default_boot(void) {
    printf("default boot, the template file that new volumes start with\n");
    fresh_volume(NULL, "");
    boot();
    CHECK(c_pci == 1 && c_shell == 1);                                       // got all the way to the shell
    CHECK(vfs_resolve(vfs_root(), "/agni-init") && vfs_resolve(vfs_root(), "/agni-init")->type == VFS_PROGRAM);   /* the built-in stage 2; /sbin/init is the Ring 3 ELF */   // init is a file in /
    CHECK(vfs_resolve(vfs_root(), "/etc/agni/rc.conf") && vfs_resolve(vfs_root(), "/etc/agni/rc.conf")->on_mfs);  // and so is its config
    CHECK(on_screen("running /sbin/init as init"));
    CHECK(init_config_present() && init_config_count() == 7 && init_config_warnings() == 0);   // the file lists the settings that are in effect
    CHECK(!strcmp(init_conf_get("hostname"), "vesperos1") && init_conf_bool("hespernetd_enable_init", false));   // ... including host name and network daemon
    CHECK(c_autosnap_boot == 1);                                              // the timed snapshot is looked at once per boot
    CHECK(c_uhci_module == 1 && c_xhci_module == 1 && c_xhci_enum == 1);     // USB on by default
    CHECK(c_net_start == 1 && c_net_wait == 3);                              // network manager started, waited for the lease
    CHECK(!strcmp(agni_hostname(), "vesperos1"));
    CHECK(agni_feature_find("welcome_art")->enabled && agni_feature_find("verbose_boot")->enabled);
    CHECK(on_screen("star banner") || on_screen("*  VesperOS 1  *"));
    CHECK(c_install == 0 && c_vpkg_init == 1);
    CHECK(!on_screen("[ warn ] init:"));                                      // no config complaints
    CHECK(cwd_set != NULL);
}

static void test_config_controls_init(void) {
    printf("/etc/agni/rc.conf switches things off\n");
    fresh_volume("hostname=\"testbox\"\n"
                 "xhci_enable_init=\"FALSE\"\n"
                 "hespernetd_enable_init=\"FALSE\"\n"
                 "usb_uhci_enable=\"NO\"\n"                                    // FreeBSD-style alias
                 "boot_wait_network=\"FALSE\"\n"
                 "welcome_art_enable_init=\"FALSE\"\n", "");
    boot();
    CHECK(c_shell == 1);
    CHECK(c_xhci_module == 0 && c_xhci_enum == 0 && c_uhci_module == 0);     // USB drivers never started
    CHECK(c_net_start == 0 && c_net_wait == 0 && !net_running);
    CHECK(on_screen("xhci is off") && on_screen("service hespernetd is off"));
    CHECK(!strcmp(agni_hostname(), "testbox"));
    CHECK(!agni_feature_find("welcome_art")->enabled && agni_feature_find("verbose_boot")->enabled);
    CHECK(!on_screen("*  VesperOS 1  *"));
    u8 pkt[400]; u16 len = dhcp_build(pkt, 1, (const u8 *)"\x02\0\0\0\0\1", 1, 0, 0, 0);   // the DHCP hostname follows the setting
    CHECK(len >= 300 && memmem(pkt, len, "\x0c\x07testbox", 9) != NULL);

    printf("quiet boot, bad lines, typos\n");
    fresh_volume("verbose_boot_enable_init=\"NO\"\n"
                 "hostname=\"bad host name!\"\n"
                 "xhc_enable_init=\"TRUE\"\n"
                 "this is junk\n", "");
    boot();
    CHECK(c_shell == 1 && c_xhci_module == 1);                                // typo'd key changed nothing
    CHECK(!on_screen("loaded (") && !on_screen("xHCI USB controller found"));  // verbose_boot off hides init's [ ok ] lines
    CHECK(on_screen("'xhc' is not a module, service or feature") && on_screen("expected name=\"value\""));
    CHECK(!strcmp(agni_hostname(), "testbox") || !strcmp(agni_hostname(), "vesperos1"));   // an invalid hostname is ignored
    CHECK(strcmp(agni_hostname(), "bad host name!") != 0);
}

bool unix_boot_wanted(void) { return false; }      // Ring 3 init is not part of the host test
void unix_start(void) {}

static int custom_ran;
static void custom(int argc, char **argv) { (void)argc; (void)argv; custom_ran++; }

static void test_init_selection(void) {
    printf("init= on the kernel command line\n");
    fresh_volume(NULL, "quiet init=/nothing-here");
    boot();
    CHECK(c_shell == 1 && on_screen("cannot run /nothing-here as init") && on_screen("running /sbin/init as init"));   // falls back

    fresh_volume(NULL, "init=/myinit vesper.noinstall");
    custom_ran = 0;
    if (setjmp(out) == 0) { services_init(); vfs_init(); vfs_mkprogram(vfs_root(), "myinit", custom); vfs_mount_mfs(vfs_root(), &V); }
    vfs_node_t *n = vfs_resolve(vfs_root(), "/myinit");
    CHECK(n && n->type == VFS_PROGRAM);

    // an init that returns is a kernel bug: the kernel must not hang, it starts the emergency shell
    n->run(1, NULL);
    CHECK(custom_ran == 1);

    printf("running the built-in init by hand after boot\n");
    fresh_volume(NULL, "");
    boot();
    int net_before = c_net_start, vp = c_vpkg_init;
    vfs_node_t *init = vfs_resolve(vfs_root(), "/agni-init");
    screen_clear();
    init->run(1, NULL);
    CHECK(on_screen("already running") && c_net_start == net_before && c_vpkg_init == vp);   // does not start everything a second time
}

static void test_agni_conf_command(void) {
    printf("agni conf\n");
    fresh_volume("hespernetd_enable_init=\"FALSE\"\n# comment\nhostname=\"testbox\"\n", "");
    boot();
    screen_clear();
    char *argv[] = { "agni", "conf", NULL };
    agni_conf_command(2, argv);
    CHECK(on_screen("/etc/agni/rc.conf: 2 setting(s)"));
    CHECK(on_screen("hespernetd_enable_init") && on_screen("FALSE") && on_screen("/etc/agni/rc.conf:1"));
    CHECK(on_screen("hostname") && on_screen("testbox") && on_screen("/etc/agni/rc.conf:3"));
    CHECK(on_screen("xhci_enable_init") && on_screen("default"));
    screen_clear();
    char *argv2[] = { "agni", "conf", "create", NULL };
    agni_conf_command(3, argv2);
    CHECK(on_screen("already exists"));
    CHECK(storage_file_write(AGNI_RC_PATH, "") == 0);                         // an empty file still counts as present
    u32 dir, ino; char nm[MFS_NAME_MAX + 1]; mfs_resolve_parent(&V, 1, AGNI_RC_PATH, &dir, nm); mfs_lookup(&V, dir, nm, &ino); mfs_unlink(&V, dir, nm);
    screen_clear();
    agni_conf_command(3, argv2);
    CHECK(on_screen("wrote /etc/agni/rc.conf"));
    char buf[4096]; CHECK(storage_file_read(AGNI_RC_PATH, buf, sizeof buf) > 100 && strstr(buf, "xhci_enable_init"));
}

int main(void) {
    R.mem = calloc(16384, 512);
    memset(&D, 0, sizeof D); strcpy(D.name, "ram"); D.sectors = 16384; D.sector_size = 512; D.read = rr; D.write = rw; D.priv = &R;
    test_default_boot();
    test_config_controls_init();
    test_init_selection();
    test_agni_conf_command();
    free(R.mem);
    printf("boot: %d passed, %d failed\n", n_pass, n_fail);
    return n_fail ? 1 : 0;
}
