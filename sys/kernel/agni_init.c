// SPDX-License-Identifier: BSD-3-Clause
#include "../include/version.h"
#include "../include/arch.h"
#include "../include/stack.h"
#include "agni_init.h"
#include "task.h"
#include "twsh.h"
#include "vga.h"
#include "vfs.h"
#include "procfs.h"
#include "../bundled/se.h"
#include "pmm.h"
#include "modules.h"
#include "services.h"
#include "string.h"
#include "athenalibc.h"
#include "installer.h"
#include "storage_mount.h"
#include "init.h"
#include "multiboot2.h"
#include "users.h"
#include "rc_template.h"
#include "../drivers/hid.h"
#include "../drivers/pci.h"
#include "../drivers/usb_uhci.h"
#include "../drivers/xhci.h"
#include "../drivers/diskdetect.h"
#include "../drivers/blk.h"
#include "../net/hespernetd.h"
#include "../net/netcmd.h"
#include "../net/tcpnet.h"
#include "../net/dhcp.h"
#include "../net/netutil.h"

extern mb2_info_t g_mb2;
void arch_mem_init(void);

// ---- features and hostname

static agni_feature_t features[] = {
    { "welcome_art",  "show the star banner at login",       true },
    { "verbose_boot", "print each subsystem as it comes up", true },
};
#define FEATURE_COUNT (int)(sizeof(features) / sizeof(features[0]))

int              agni_feature_count(void) { return FEATURE_COUNT; }
agni_feature_t *agni_feature_at(int i) { return (i >= 0 && i < FEATURE_COUNT) ? &features[i] : NULL; }
agni_feature_t *agni_feature_find(const char *name) {
    for (int i = 0; i < FEATURE_COUNT; i++) if (k_streq(features[i].name, name)) return &features[i];
    return NULL;
}

static bool init_running = false;                         // /sbin/init runs once per boot
static char hostname[64] = VESPER_HOSTNAME;
const char *agni_hostname(void) { return hostname; }

void agni_boot_line(const char *msg, int status) {
    if (status != AGNI_FAIL && !features[1].enabled) return;
    vga_puts_col(msg, status == AGNI_OK ? VGA_LIGHT_GREEN : status == AGNI_FAIL ? VGA_LIGHT_RED : VGA_WHITE, VGA_BLACK);
    vga_putc('\n');
}

void agni_rc_step(const char *what, int ok, const char *detail) {
    vga_puts_col(what, VGA_WHITE, VGA_BLACK);
    if (ok) { vga_puts_col(": ", VGA_WHITE, VGA_BLACK); vga_puts_col("done\n", VGA_LIGHT_GREEN, VGA_BLACK); return; }
    vga_puts_col(": FAILED", VGA_LIGHT_RED, VGA_BLACK);
    if (detail && detail[0]) { vga_puts_col(" (", VGA_LIGHT_RED, VGA_BLACK); vga_puts_col(detail, VGA_LIGHT_RED, VGA_BLACK); vga_puts_col(")", VGA_LIGHT_RED, VGA_BLACK); }
    vga_putc('\n');
}

static void print_usb_line(const char *l) { vga_puts("        "); vga_puts(l); vga_putc('\n'); }

// ---- stage 1, the kernel's side

static bool cmdline_get(const char *key, char *out, size_t n) {
    const char *p = g_mb2.cmdline;
    size_t kl = k_strlen(key);
    while (*p) {
        if ((p == g_mb2.cmdline || p[-1] == ' ') && !k_strncmp(p, key, kl)) {
            p += kl;
            size_t i = 0;
            while (*p && *p != ' ' && i + 1 < n) out[i++] = *p++;
            out[i] = 0;
            return i > 0;
        }
        p++;
    }
    return false;
}

static void run_init(void) {
    // Stage 1 hands over to Agni's stage 2 (agni_init_main: USB, network, packages, then the Ring 3 /sbin/init if base.tar put one on the volume).
    // /sbin/init on the volume is an ELF file for stage 2 to exec, it is NOT the in-kernel program, so it must never be looked up as one here
    // (doing so used to fail with "not a program" and dropped every boot into the emergency shell with no USB keyboard).
    char custom[64];
    if (cmdline_get("init=", custom, sizeof custom)) {          // init=/path on the command line: an in-kernel program, tried first
        vfs_node_t *nd = vfs_resolve(vfs_root(), custom);
        if (nd && nd->type == VFS_PROGRAM && nd->run) {
            char m[96];
            k_snprintf(m, sizeof m, "running %s as init", custom);
            agni_boot_line(m, 1);
            char *argv[2] = { custom, NULL };
            nd->run(1, argv);
            vga_puts_col("kernel: init exited, that must not happen\n", VGA_LIGHT_RED, VGA_BLACK);
            shell_main();
            return;
        }
        char m[96];
        k_snprintf(m, sizeof m, "cannot run %s as init (not a program)", custom);
        agni_boot_line(m, 0);
    }
    agni_boot_line("running /sbin/init as init (Agni stage 2)", 1);
    char *argv[2] = { (char *)"/sbin/init", NULL };
    agni_init_main(1, argv);                                      // starts the shell and never comes back
    vga_puts_col("kernel: init exited, that must not happen\n", VGA_LIGHT_RED, VGA_BLACK);
    vga_puts_col("kernel: no working init, starting the emergency shell\n", VGA_LIGHT_RED, VGA_BLACK);
    shell_main();
}

extern char boot_stack_bottom[];
int task_stacks_ok(void);
// the boot thread's stack and every process's kernel stack carry a marker word at their lowest address; if one changed, a stack ran out
void agni_stack_check(void) {
    if (*(u64 *)boot_stack_bottom != KSTACK_CANARY || !task_stacks_ok()) {
        vga_set_color(VGA_WHITE, VGA_RED); vga_clear();
        vga_puts("\n  VesperOS has stopped: a kernel stack overflowed\n\n"
                 "  What happened\n    A kernel stack grew past its end and overwrote the memory below it.\n    A bug in the kernel, not something you did.\n\n"
                 "  Your files\n    Changes are written atomically: everything up to the last commit is\n    intact.\n\n"
                 "  What to do\n    Restart the machine and report what you were doing when it happened.\n");
        for (;;) __asm__ volatile ("cli; hlt");
    }
}

void agni_boot(void) {
    *(u64 *)boot_stack_bottom = KSTACK_CANARY;
    init_running = false;
    k_strcpy(hostname, VESPER_HOSTNAME);
    for (int i = 0; i < FEATURE_COUNT; i++) features[i].enabled = true;
    vga_init();
    vga_puts_col(VESPER_OS_FULLNAME " (" VESPER_KERNEL_NAME " " VESPER_KERNEL_TAG ", " VESPER_ARCH ")\n", VGA_WHITE, VGA_BLACK);
    vga_puts_col("Copyright (c) 2026 The VesperOS Project. BSD 3-Clause license.\n\n", VGA_WHITE, VGA_BLACK);

    services_init();
    hid_core_init();
    vfs_init();
    procfs_attach_kernel();                                   // /proc and /sys, before the volume is mounted so they merge with its /proc and /sys
    shell_register_commands();
    users_init();
    shell_set_cwd(vfs_root());
    vfs_mkprogram(vfs_root(), "agni-init", agni_init_main);    // the built-in stage 2, also reachable by hand as /agni-init (the Ring 3 /sbin/init is a separate ELF file on the volume)

    modules_init();
    agni_boot_line("ps2kbd module loaded", 1);
    agni_boot_line("ps2mouse module loaded", 1);
    agni_boot_line(arch_describe(), 1);

    arch_mem_init();                                          // hands the RAM to the frame allocator: at most 16 GiB
    {   char m[120]; u64 mib = g_mb2.total_ram_bytes >> 20, use = (pmm_total_frames() * PMM_PAGE) >> 20;
        k_snprintf(m, sizeof m, "memory: %u MiB reported by the firmware, %u MiB usable by the kernel", (u32)mib, (u32)(use + 16));
        agni_boot_line(m, AGNI_OK);
        if (pmm_ignored_bytes() >= (1u << 20)) {
            k_snprintf(m, sizeof m, "memory: the limit is 16 GiB, %u MiB above it is not used", (u32)(pmm_ignored_bytes() >> 20));
            agni_boot_line(m, AGNI_INFO);
        } }

    pci_scan();
    agni_boot_line("PCI bus scanned", AGNI_OK);

    disk_detect_scan();
    {
        int dcount = disk_detect_count();
        if (dcount > 0) {
            char msg[64];
            k_snprintf(msg, sizeof(msg), "%d storage controller(s) detected (see 'lsdisk')", dcount);
            agni_boot_line(msg, 1);
        } else {
            agni_boot_line("no storage controllers detected on PCI bus", 0);
        }
    }

    {   // storage drivers: AHCI (SATA, M.2 SATA) and NVMe (M.2 NVMe), they load before the config file can be read
        module_enable("ahci");
        module_enable("nvme");
        char msg[80];
        for (int i = 0; i < blk_count(); i++) {
            blk_dev_t *d = blk_get(i);
            char sz[24];
            blk_size_str(d->sectors * d->sector_size, sz, sizeof sz);
            k_snprintf(msg, sizeof msg, "%s: %s %s", d->name, sz, d->model);
            agni_boot_line(msg, 1);
        }
        if (blk_count() == 0 && disk_detect_count() > 0) {
            agni_boot_line("storage controller present but no disk was brought up (see 'lsdisk -v')", 0);
            for (int i = 0; i < blk_log_count() && i < 4; i++) { vga_puts("        "); vga_puts(blk_log_at(i)); vga_putc('\n'); }
        }
    }

    {   // / = the MFS volume: the installed disk's data partition, or a RAM volume on a live/installer boot
        storage_mount_boot(k_strstr(g_mb2.cmdline, "vesper.install") != NULL);
        char ml[96];
        k_snprintf(ml, sizeof ml, storage_mfs_persistent() ? "MFS mounted at / (persistent, copy-on-write)" : "MFS mounted at / (RAM only: install to keep files)");
        agni_boot_line(ml, 1);
        if (storage_mount_note()[0]) agni_boot_line(storage_mount_note(), AGNI_INFO);
        {   const char *sn = storage_autosnap_boot();                       // timed snapshot due? (/boot/vesperkrnl/MFS.conf)
            if (storage_space_note()[0]) agni_boot_line(storage_space_note(), strstr(storage_space_note(), "still below") ? AGNI_FAIL : AGNI_INFO);
            if (sn) { char sl[96]; k_snprintf(sl, sizeof sl, "MFS snapshot %s taken (automatic, /boot/vesperkrnl/MFS.conf)", sn); agni_boot_line(sl, 1); }
            if (storage_scrub_boot() < 0) agni_boot_line("MFS integrity scrub found damage: see /var/log/mfs-scrub.log, run 'mfs scrub', consider 'mfs rollback <snapshot>'", AGNI_FAIL);
            else if (storage_scrub_ran()) agni_boot_line("MFS integrity scrub: every block verified, volume clean", AGNI_OK); }
        vfs_node_t *home = vfs_resolve(vfs_root(), "/root");
        if (home) shell_set_cwd(home);                    // new files land on persistent storage by default
    }

    run_init();
    while (1) __asm__ volatile ("cli; hlt");
}

// ---- /sbin/init

static bool known_name(const char *name) {
    return module_exists(name) || service_status(name) >= 0 || agni_feature_find(name) != NULL;
}

static void off_by_config(const char *what) {
    char m[96];
    k_snprintf(m, sizeof m, "%s is off (" AGNI_RC_PATH ")", what);
    agni_boot_line(m, 1);
}

void agni_init_main(int argc, char **argv) {
    (void)argc; (void)argv;
    if (init_running) { vga_puts("agni-init: already running, the kernel starts it once at boot\n"); return; }
    init_running = true;

    vga_puts_col("\nAgni: starting multi-user boot (/etc/agni/rc.conf)\n", VGA_WHITE, VGA_BLACK);

    // 1. the config file, then the settings init itself reads
    init_config_load();
    if (storage_mfs_persistent() && init_config_present() && init_config_count() == 0) {      // an older volume: every line is commented out
        int r = init_config_create(agni_hostname());                                            // -> rewrite it with the settings that are really in effect
        if (r >= 0) { init_config_load(); agni_boot_line(AGNI_RC_PATH " had no active settings: rewrote it with the settings in effect", 1); }
    }
    for (int i = 0; i < FEATURE_COUNT; i++) features[i].enabled = init_wanted(features[i].name, true, NULL);
    if (init_config_present()) {
        char m[96];
        k_snprintf(m, sizeof m, AGNI_RC_PATH " loaded (%d setting%s)", init_config_count(), init_config_count() == 1 ? "" : "s");
        agni_boot_line(m, 1);
    }
    const char *hn = init_conf_get("hostname");
    if (hn) {
        if (agni_hostname_ok(hn)) { k_strcpy(hostname, hn); dhcp_set_hostname(hostname); }
        else agni_boot_line("hostname in " AGNI_RC_PATH " is not a valid name, ignored", 0);
    }

    // 2. what can be started
    services_register("hespernetd", "HesperNet network manager (NIC drivers, DHCP, ARP, ICMP, UDP, DNS)",
                      hespernetd_service_start, hespernetd_service_stop, false);
    services_set_default_on("hespernetd", true);
    init_config_check_names(known_name);

    // 3. USB
    init_src_t src;
    if (init_wanted("usb_uhci", true, &src)) {
        if (module_enable("usb_uhci") == 1 && usb_uhci_present()) {
            agni_boot_line("UHCI USB controller found and reset", 1);
            usb_uhci_enumerate();
            if (usb_uhci_hid_count() > 0) agni_boot_line("USB HID device(s) enumerated", 1);
            else agni_boot_line("no USB HID devices found on root ports", AGNI_INFO);
        } else {
            agni_boot_line("no UHCI USB controller present (fine with PS/2 or xHCI)", AGNI_INFO);
        }
    } else off_by_config("usb_uhci");

    if (init_wanted("xhci", true, &src)) {
        if (module_enable("xhci") == 1 && xhci_present()) {
            agni_boot_line("xHCI USB controller found and reset", 1);
            xhci_enumerate();
            if (xhci_hid_count() > 0) {
                agni_boot_line("USB HID device(s) enumerated via xHCI", 1);
            } else {
                // always printed, with no working keyboard this is the only way to see what went wrong
                agni_boot_line("xHCI controller is up but NO USB HID device was enumerated", 0);
                vga_puts("        (hot plug is on: plug it in now, or run 'lsusb -v')\n");
                xhci_diag_lines(print_usb_line);
            }
        } else {
            agni_boot_line("no xHCI USB controller present", AGNI_INFO);
        }
    } else off_by_config("xhci");

    // 4. services: hespernetd by default, anything `agni enable`d, then what the config file says
    snapboot_glue_run();                                      // "restore a snapshot" boot entry: keyboard is up here (xHCI included)
    kld_boot();                                               // modules.conf: built-in drivers to start, .ko files to load
    init_boot();
    if (hespernetd_running()) {
        agni_boot_line("hespernetd started (network manager)", 1);
        if (init_conf_bool("boot_wait_network", true)) {
            u32 net_t0 = net_time_ms();
            while (!hespernetd_boot_ready(net_t0)) shell_pump_input();     // up to 8 s for link + DHCP
        }
    }
    tcpnet_set_pump(shell_pump_input);                    // blocking TCP calls keep the keyboard/NIC/USB serviced while they wait
    netcmd_boot_report(features[1].enabled);
    netcmd_notice_sync();

    // 5. the base system's own programs (packages installed with vpkg are files on the volume, there is nothing to restore)
    se_register();

    // 6. banner, installer on the install entry, then the console shell
    vga_putc('\n');
    if (features[0].enabled) vga_puts_col("   *  " VESPER_OS_FULLNAME "  *\n", VGA_WHITE, VGA_BLACK);
    vfs_node_t *motd = vfs_find_child(vfs_dir_etc, "motd");
    if (motd) vga_puts(motd->text);
    vga_putc('\n');

    if (k_strstr(g_mb2.cmdline, "vesper.install")) {      // booted from the ISO's "Install VesperOS 1" menu entry
        installer_wizard();
        vga_puts("\nType 'install-vesper' to run the installer again, or 'help'.\n\n");
    }
#ifdef __x86_64__
    users_load();                                        // /etc/passwd and /etc/shadow from the mounted volume: login(1) checks against them
    if (unix_boot_wanted()) unix_start();               // /sbin/init in Ring 3 as PID 1; returns only if it could not start
#endif
    shell_main();
}

// ---- `agni conf`

static const char *src_text(init_src_t s, const char *key, char *buf, size_t n) {
    if (s == INIT_SRC_RCCONF) {
        int line = 0;
        for (int i = 0; ; i++) {
            const char *k = init_conf_key(i, &line);
            if (!k) { line = 0; break; }
            if (k_streq(k, key)) break;
        }
        char alias[48];
        if (line == 0 && k_strlen(key) > 12) {            // the file used the _enable alias
            k_memcpy(alias, key, k_strlen(key) - 5); alias[k_strlen(key) - 5] = 0;
            for (int i = 0; ; i++) { const char *k = init_conf_key(i, &line); if (!k) { line = 0; break; } if (k_streq(k, alias)) break; }
        }
        k_snprintf(buf, n, AGNI_RC_PATH ":%d", line);
        return buf;
    }
    return s == INIT_SRC_LIST ? "/var/lib/agni/enabled/" : "default";
}

static void conf_row(const char *key, const char *val, const char *where) {
    char l[120];
    k_snprintf(l, sizeof l, "  %s", key);
    vga_puts(l);
    for (size_t i = k_strlen(l); i < 28; i++) vga_putc(' ');
    k_snprintf(l, sizeof l, "%s", val);
    vga_puts(l);
    for (size_t i = k_strlen(l); i < 12; i++) vga_putc(' ');
    vga_puts_col(where, VGA_LIGHT_GREY, VGA_BLACK);
    vga_putc('\n');
}

static void conf_enable_row(const char *name, bool dflt) {
    char key[40], where[48];
    k_snprintf(key, sizeof key, "%s_enable_init", name);
    for (char *c = key; *c; c++) if (*c == '-') *c = '_';
    init_src_t s;
    bool on = init_wanted(name, dflt, &s);
    conf_row(key, on ? "TRUE" : "FALSE", src_text(s, key, where, sizeof where));
}

void agni_conf_command(int argc, char **argv) {
    if (argc > 2 && k_streq(argv[2], "create")) {
        int r = init_config_create(agni_hostname());
        if (r == 1) vga_puts("wrote " AGNI_RC_PATH " (the settings in effect, edit them and reboot)\n");
        else if (r == 2) vga_puts("rewrote " AGNI_RC_PATH ": it had no active setting, the host name was kept\n");
        else if (r == 0) vga_puts(AGNI_RC_PATH " already exists, left alone\n");
        else vga_puts("agni conf: could not write " AGNI_RC_PATH " (volume full or I/O error)\n");
        return;
    }
    if (argc > 2) { vga_puts("usage: agni conf [create]\n"); return; }

    vga_puts_col("-- init settings in effect --\n", VGA_LIGHT_CYAN, VGA_BLACK);
    if (init_config_present()) {
        char l[96];
        k_snprintf(l, sizeof l, AGNI_RC_PATH ": %d setting(s), %d warning(s)\n", init_config_count(), init_config_warnings());
        vga_puts(l);
    } else {
        vga_puts(AGNI_RC_PATH ": not present, built-in defaults ('agni conf create' writes a template)\n");
    }
    char where[48];
    const char *hn = init_conf_get("hostname");
    conf_row("hostname", agni_hostname(), hn ? src_text(INIT_SRC_RCCONF, "hostname", where, sizeof where) : "default");
    bool bw = init_conf_bool("boot_wait_network", true);
    conf_row("boot_wait_network", bw ? "TRUE" : "FALSE", init_conf_get("boot_wait_network") ? src_text(INIT_SRC_RCCONF, "boot_wait_network", where, sizeof where) : "default");
    conf_enable_row("usb_uhci", true);
    conf_enable_row("xhci", true);
    for (int i = 0; i < services_count(); i++) conf_enable_row(services_name_at(i), services_default_on(services_name_at(i)));
    for (int i = 0; i < FEATURE_COUNT; i++) conf_enable_row(features[i].name, true);
    vga_puts("(storage drivers load before the file can be read and have no setting)\n");
}
