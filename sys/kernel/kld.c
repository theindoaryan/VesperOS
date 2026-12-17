// SPDX-License-Identifier: BSD-3-Clause
// glue between the module loader (kmod.c), the built-in module registry (modules.c), /etc/agni/modules.conf and the shell commands
// kldload, kldunload and kldstat (FreeBSD's names). See kldload(8), modules.conf(5).
#include "kmod.h"
#include "modconf.h"
#include "modules.h"
#include "agni_init.h"
#include "storage_mount.h"
#include "string.h"
#include "vga.h"

static void put_num(u32 v) { vga_put_dec(v); }

// names that may appear in modules.conf but are always part of the kernel: nothing to start or load for them
static bool always_builtin(const char *n) {
    static const char *const names[] = { "ahci", "nvme", "pci", "ethernet", "e1000", "rtl8139", "rtl8168", "virtio_net", "virtio-net", "hespernetd", NULL };
    for (int i = 0; names[i]; i++) if (k_streq(n, names[i])) return true;
    return false;
}

static const char *alias(const char *n) { return k_streq(n, "uhci") ? "usb_uhci" : n; }       // modules.conf says uhci, the registry says usb_uhci

// modules.conf at boot: switch on what is listed. Built-in optional drivers are started; anything else is loaded from /lib/modules/aether.
void kld_boot(void) {
    static char text[2048]; static modconf_t mc;
    kmod_read_file = storage_file_read;
    int n = storage_file_read("/etc/agni/modules.conf", text, sizeof text - 1);
    if (n < 0) { agni_boot_line("no /etc/agni/modules.conf: only the built-in drivers selected by rc.conf are started", AGNI_INFO); return; }
    text[n] = 0; modconf_parse(text, (u32)n, &mc);
    if (mc.bad) { char m[120]; k_strcpy(m, "/etc/agni/modules.conf: "); k_strcat(m, mc.first_error); agni_boot_line(m, AGNI_FAIL); }
    for (int i = 0; i < mc.n; i++) {
        const char *name = alias(mc.e[i].name);
        if (!mc.e[i].on || always_builtin(name)) continue;                                 // false never unloads anything at boot, it just does not load
        char step[64]; k_strcpy(step, "Loading kernel module "); k_strcat(step, mc.e[i].name);
        if (module_exists(name)) {
            int r = module_enable(name);
            if (r == 1) agni_rc_step(step, 1, NULL);                                       // 0: it was already up (rc.conf started it): nothing to say
            continue;
        }
        if (kmod_loaded(name)) continue;
        char err[96]; int r = kmod_load_name(name, err, sizeof err);
        agni_rc_step(step, r == 0, err);
    }
}

static void kind_line(const char *name, const char *desc, bool loaded) {
    vga_puts(loaded ? "  built in   up        " : "  built in   not up    ");
    vga_puts(name); for (size_t k = k_strlen(name); k < 12; k++) vga_putc(' ');
    vga_puts(desc); vga_putc('\n');
}

void kld_command(int argc, char **argv) {
    const char *c = argv[0]; char err[120];
    if (k_streq(c, "kldstat")) {
        vga_puts("  KIND       STATE     NAME        DESCRIPTION\n  kernel     running   vesperkrnl  the kernel image itself\n");
        module_list(kind_line);
        for (int i = 0; i < kmod_count(); i++) {
            const kmod_info_t *m = kmod_at(i);
            vga_puts("  loadable   loaded    "); vga_puts(m->name); for (size_t k = k_strlen(m->name); k < 12; k++) vga_putc(' ');
            vga_puts(m->desc); vga_puts(" ("); put_num((u32)m->size); vga_puts(" bytes)\n");
        }
        return;
    }
    if (argc < 2) { vga_puts_col(k_streq(c, "kldload") ? "usage: kldload <module>\n" : "usage: kldunload <module>\n", VGA_LIGHT_RED, VGA_BLACK); return; }
    const char *name = alias(argv[1]);
    if (k_streq(c, "kldload")) {
        if (module_exists(name)) { int r = module_enable(name); vga_puts(r == 1 ? "started built-in driver " : "already up: "); vga_puts(name); vga_putc('\n'); return; }
        int r = kmod_load_name(name, err, sizeof err);
        if (r == 0) { vga_puts_col("loaded ", VGA_LIGHT_GREEN, VGA_BLACK); vga_puts_col(name, VGA_LIGHT_GREEN, VGA_BLACK); vga_putc('\n'); }
        else { vga_puts_col("kldload: ", VGA_LIGHT_RED, VGA_BLACK); vga_puts_col(err, VGA_LIGHT_RED, VGA_BLACK); vga_putc('\n'); }
        return;
    }
    if (module_exists(name)) {
        int r = module_disable(name);
        vga_puts(r == -2 ? "kldunload: that driver is built into the kernel and cannot be unloaded\n" : r == 1 ? "stopped " : "it was not up\n");
        if (r == 1) { vga_puts(name); vga_putc('\n'); }
        return;
    }
    int r = kmod_unload(name, err, sizeof err);
    if (r == 0) { vga_puts("unloaded "); vga_puts(name); vga_putc('\n'); } else { vga_puts_col("kldunload: ", VGA_LIGHT_RED, VGA_BLACK); vga_puts_col(err, VGA_LIGHT_RED, VGA_BLACK); vga_putc('\n'); }
}
