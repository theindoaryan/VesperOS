// SPDX-License-Identifier: BSD-3-Clause
// installer wizard: picks disk, arch, firmware mode and options
// then hands the config to installer_run() in installer.c
#include "installer.h"
#include "twsh.h"
#include "vga.h"
#include "string.h"
#include "athenalibc.h"
#include "cpuid.h"
#include "multiboot2.h"
#include "mfsfs.h"
#include "storage_mount.h"
#include "rtc.h"
#include "rc_template.h"
#include "timezones.h"
#include "../include/version.h"
#include "../include/arch.h"
#include "../drivers/blk.h"

extern mb2_info_t g_mb2;

static const u8 *find_mod(const char *name, u32 *len) {
    for (int i = 0; i < g_mb2.mod_count; i++)
        if (k_streq(g_mb2.mods[i].name, name)) {
            *len = g_mb2.mods[i].end - g_mb2.mods[i].start;
            return (const u8 *)(uptr)g_mb2.mods[i].start;
        }
    *len = 0;
    return NULL;
}
static inst_blob_t mod(const char *name) { inst_blob_t b; b.data = find_mod(name, &b.len); return b; }

static void say(const char *s) { vga_puts(s); }
static void sayn(u32 v) { vga_put_dec(v); }

static void log_cb(int lvl, const char *msg) {
    static const char *tag[] = { "[ .. ] ", "[ ok ] ", "[warn] ", "[FAIL] " };
    static const u8 col[] = { VGA_LIGHT_GREY, VGA_LIGHT_GREEN, VGA_YELLOW, VGA_LIGHT_RED };
    if (lvl < 0 || lvl > 3) lvl = 0;
    vga_puts_col(tag[lvl], col[lvl], VGA_BLACK);
    say(msg); say("\n");
}

static void prompt(const char *q, char *buf, int max) {
    vga_puts_col(q, VGA_LIGHT_CYAN, VGA_BLACK);
    agni_readline(buf, max);
}

static bool yes(const char *q, bool dflt) {
    char b[16];
    prompt(q, b, sizeof b);
    if (b[0] == 0) return dflt;
    return b[0] == 'y' || b[0] == 'Y';
}

static int parse_num(const char *s) {
    if (!*s) return -1;
    int v = 0;
    for (; *s; s++) { if (*s < '0' || *s > '9') return -1; v = v * 10 + (*s - '0'); if (v > 1000) return -1; }
    return v;
}

// ---- time zone: pick a region, then a zone from a numbered page or by typing part of a name
static int tz_lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
static bool tz_has(const char *hay, const char *needle) {
    for (; *hay; hay++) { const char *h = hay, *n = needle; while (*n && *h && tz_lower(*h) == tz_lower(*n)) { h++; n++; } if (!*n) return true; }
    return false;
}
static void tz_show(const tz_zone_t *z, int number) {
    char off[10]; tz_fmt_offset(z->std_min, off);
    say("  ["); sayn((u32)number); say("]"); for (int pad = number < 10 ? 2 : (number < 100 ? 1 : 0); pad > 0; pad--) vga_putc(' ');
    say(" "); say(z->name); for (size_t k = k_strlen(z->name); k < 34; k++) vga_putc(' ');
    say(off); say(z->rule != TZR_NONE ? "  daylight saving\n" : "\n");
}
static bool tz_pick(char *out, size_t outsz) {
    static int hits[200];                                      // indexes into the zone table that the current list shows
    char in[48];
    out[0] = 0;
    say("  Zones are listed as in the IANA time zone database. Pick a region:\n");
    say("  [1] America/   North, Central and South America and the Caribbean\n");
    say("  [2] Europe/    including the UK, Ireland, Moscow and Istanbul\n");
    say("  [3] UTC        no zone, clock shows UTC (default)\n");
    prompt("Region [3]: ", in, sizeof in);
    int r = in[0] ? parse_num(in) : 3;
    if (r == 3) { k_strcpy(out, "UTC"); return true; }
    if (r != 1 && r != 2) return false;
    const char *prefix = (r == 1) ? "America/" : "Europe/";
    size_t pl = k_strlen(prefix);
    int n = 0;
    for (int i = 0; i < tz_count() && n < 200; i++) if (!k_strncmp(tz_at(i)->name, prefix, pl)) hits[n++] = i;
    int page = 0, per = 20;
    for (int tries = 0; tries < 30; tries++) {
        int first = page * per;
        say("\n");
        for (int k = first; k < first + per && k < n; k++) tz_show(tz_at(hits[k]), k + 1);
        say("  showing "); sayn((u32)first + 1); say("-"); sayn((u32)(first + per < n ? first + per : n)); say(" of "); sayn((u32)n); say("\n");
        prompt("Number, part of a name to search (e.g. 'port'), n = next page, p = back, Enter = cancel: ", in, sizeof in);
        if (!in[0]) return false;
        if (in[0] == 'n' && !in[1]) { if (first + per < n) page++; continue; }
        if (in[0] == 'p' && !in[1]) { if (page > 0) page--; continue; }
        int pick = parse_num(in);
        if (pick >= 1 && pick <= n) {
            const tz_zone_t *z = tz_at(hits[pick - 1]);
            if (k_strlen(z->name) >= outsz) return false;
            k_strcpy(out, z->name); return true;
        }
        if (pick >= 0) { say("No such number.\n"); continue; }
        int m = 0, found[200];                                 // not a number: search by name inside this region
        for (int k = 0; k < n; k++) if (tz_has(tz_at(hits[k])->name + pl, in)) found[m++] = hits[k];
        if (m == 0) { say("Nothing matches that.\n"); continue; }
        if (m == 1) { say("  -> "); say(tz_at(found[0])->name); say("\n"); k_strcpy(out, tz_at(found[0])->name); return true; }
        for (int k = 0; k < m; k++) hits[k] = found[k];        // narrow the list to the matches and show them as the new pages
        n = m; page = 0;
    }
    return false;
}

// what is on the disk now? Shown before the user commits to erasing it
static void describe(blk_dev_t *d, char *out, size_t n) {
    if (d->sector_size != 512) { k_snprintf(out, n, "%u-byte sectors: NOT supported by the installer", d->sector_size); return; }
    u8 s[512];
    if (blk_read(d, 0, 1, s)) { k_strcpy(out, "unreadable"); return; }
    u8 g[2048];
    if (d->sectors > 40 && blk_read(d, 1, 1, g) == 0 && k_strncmp((const char *)g, "EFI PART", 8) == 0) {
        int used = 0;
        if (blk_read(d, 2, 4, g) == 0)
            for (int i = 0; i < 16; i++) { bool z = true; for (int k = 0; k < 16; k++) if (g[i * 128 + k]) z = false; if (!z) used++; }
        k_snprintf(out, n, "GPT, %d partition(s) in use", used);
        return;
    }
    if (s[510] == 0x55 && s[511] == 0xAA) {
        int used = 0;
        for (int i = 0; i < 4; i++) if (s[446 + 16 * i + 4]) used++;
        k_snprintf(out, n, "MBR, %d partition(s) in use", used);
        return;
    }
    k_strcpy(out, "no partition table found (empty, or other data)");
}

void installer_status(void) {
    vga_puts_col("Installer status\n", VGA_LIGHT_CYAN, VGA_BLACK);
    say("  booted via : "); say(g_mb2.booted_uefi ? "UEFI\n" : "BIOS (or CSM)\n");
    say("  this kernel: " VESPER_ARCH "\n");
    say("  CPU 64-bit : "); say(cpuid_has_long_mode() ? "yes\n" : "no (VesperOS 1 needs a 64-bit CPU)\n");
    static const char *names[] = { "k64", "vbstage1", "vbstage2", "bootx64.efi", "base" };
    say("  payload    :\n");
    for (unsigned i = 0; i < sizeof names / sizeof *names; i++) {
        u32 len; find_mod(names[i], &len);
        say("    "); say(names[i]);
        for (size_t k = k_strlen(names[i]); k < 14; k++) vga_putc(' ');
        if (len) { sayn(len); say(" bytes\n"); } else say("missing\n");
    }
    say("  disks      : "); sayn((u32)blk_count()); say(" usable block device(s) (see 'lsdisk')\n");
    if (g_mb2.mod_count == 0)
        say("\nNo payload is loaded. Boot the ISO and choose an \"Install VesperOS 1\" entry in the VesperBoot menu.\n");
}

int installer_wizard(void) {
    char in[64];
    vga_puts_col("\n=== " VESPER_OS_FULLNAME " \"" VESPER_CODENAME "\" installer ===\n\n", VGA_LIGHT_MAGENTA, VGA_BLACK);

    inst_cfg_t c;
    k_memset(&c, 0, sizeof c);
    c.k64 = mod("k64"); c.base = mod("base");
    c.vb_stage1 = mod("vbstage1"); c.vb_stage2 = mod("vbstage2");
    c.efi64 = mod("bootx64.efi");
    c.log = log_cb;

    bool have_uefi = c.efi64.len != 0, have_bios = c.vb_stage1.len != 0 && c.vb_stage2.len != 0;
    if (!c.k64.len) {
        vga_puts_col("The installer payload is not loaded.\n", VGA_YELLOW, VGA_BLACK);
        say("Reboot from the ISO and pick \"Install VesperOS 1\" in the VesperBoot menu (that entry hands the kernel and the\n"
            "bootloader to this program). 'install-vesper --status' shows what is currently loaded.\n");
        return 1;
    }
    if (!have_uefi && !have_bios) {
        vga_puts_col("The ISO was built without the VesperBoot images.\n", VGA_YELLOW, VGA_BLACK);
        say("Run 'make boot' and rebuild the ISO (see docs/INSTALLER.md).\n");
        return 1;
    }
    if (blk_count() == 0) {
        vga_puts_col("No disks found.\n", VGA_YELLOW, VGA_BLACK);
        say("Only AHCI/SATA and NVMe drives are supported. If the machine has a SATA drive, set the controller to AHCI\n"
            "(not RAID/Intel RST) in the firmware setup. 'lsdisk -v' shows what the drivers found.\n");
        return 1;
    }

    // 1. disk
    vga_puts_col("Step 1/7: target disk\n", VGA_WHITE, VGA_BLACK);
    for (int i = 0; i < blk_count(); i++) {
        blk_dev_t *d = blk_get(i);
        char sz[24], what[80];
        blk_size_str(d->sectors * d->sector_size, sz, sizeof sz);
        describe(d, what, sizeof what);
        say("  ["); sayn((u32)i + 1); say("] "); vga_puts_col(d->name, VGA_LIGHT_GREEN, VGA_BLACK);
        say("  "); say(sz); say("  "); say(d->model); say("\n        currently: "); say(what); say("\n");
    }
    prompt("Install to which disk? (number, empty = cancel): ", in, sizeof in);
    int pick = parse_num(in);
    if (pick < 1 || pick > blk_count()) { say("Cancelled.\n"); return 1; }
    c.dev = blk_get(pick - 1);

    // 2. CPU check (VesperOS 1 is x86_64 only, so there is no architecture to choose)
    vga_puts_col("\nStep 2/7: CPU\n", VGA_WHITE, VGA_BLACK);
    if (cpuid_has_long_mode()) say("  64-bit (x86_64) CPU found.\n");
    else if (!yes("  This CPU cannot run VesperOS 1 (x86_64 only). Install it anyway, for another machine? [y/N]: ", false)) { say("Cancelled.\n"); return 1; }

    // 3. firmware
    vga_puts_col("\nStep 3/7: boot mode of the machine this disk will boot\n", VGA_WHITE, VGA_BLACK);
    inst_fw_t fw_default = g_mb2.booted_uefi ? INST_FW_UEFI : INST_FW_BIOS;
    if (fw_default == INST_FW_UEFI && !have_uefi) fw_default = INST_FW_BIOS;
    if (fw_default == INST_FW_BIOS && !have_bios) fw_default = INST_FW_UEFI;
    say("  This session booted via "); say(g_mb2.booted_uefi ? "UEFI" : "BIOS/CSM"); say(".\n");
    say("  UEFI -> GPT + EFI System Partition.   BIOS -> MBR + VesperBoot in the boot sector.\n");
    prompt(fw_default == INST_FW_UEFI ? "Boot mode (uefi/bios) [uefi]: " : "Boot mode (uefi/bios) [bios]: ", in, sizeof in);
    c.fw = fw_default;
    if (k_streq(in, "uefi")) c.fw = INST_FW_UEFI;
    else if (k_streq(in, "bios")) c.fw = INST_FW_BIOS;
    else if (in[0]) { say("Unrecognized answer. Cancelled.\n"); return 1; }
    if ((c.fw == INST_FW_UEFI && !have_uefi) || (c.fw == INST_FW_BIOS && !have_bios)) {
        vga_puts_col("That boot mode is not available: the ISO carries no VesperBoot image for it.\n", VGA_LIGHT_RED, VGA_BLACK);
        return 1;
    }

    // 4. time zone
    vga_puts_col("\nStep 4/7: time zone\n", VGA_WHITE, VGA_BLACK);
    if (!tz_pick(c.timezone, sizeof c.timezone)) { say("Cancelled.\n"); return 1; }

    // 5. host name
    vga_puts_col("\nStep 5/7: host name\n", VGA_WHITE, VGA_BLACK);
    say("  The computer's name on the network and in the shell prompt. Letters, digits, '-' and '.', up to 40 characters.\n");
    say("  Press Enter to use the default (" AGNI_DEFAULT_HOSTNAME ").\n");
    for (int tries = 0; ; tries++) {
        prompt("Host name [" AGNI_DEFAULT_HOSTNAME "]: ", in, sizeof in);
        if (in[0] == 0) { k_strcpy(c.hostname, AGNI_DEFAULT_HOSTNAME); break; }
        if (agni_hostname_ok(in)) { k_strcpy(c.hostname, in); break; }
        vga_puts_col("Not a valid host name (letters, digits, '-' and '.'; must not start with '-' or '.').\n", VGA_YELLOW, VGA_BLACK);
        if (tries >= 2) { say("Using the default.\n"); k_strcpy(c.hostname, AGNI_DEFAULT_HOSTNAME); break; }
    }

    // 6. accounts
    vga_puts_col("\nStep 6/7: accounts\n", VGA_WHITE, VGA_BLACK);
    say("  root is the administrator account. Give it a password, then create your own user. A user in the\n");
    say("  administrators group (wheel) can run single commands as root with 'aegis', like sudo.\n");
    {
        char p1[64], p2[64]; u8 salt[8];
        for (;;) {
            vga_puts_col("Root password: ", VGA_LIGHT_CYAN, VGA_BLACK); agni_readsecret(p1, sizeof p1);
            vga_puts_col("Retype it: ", VGA_LIGHT_CYAN, VGA_BLACK); agni_readsecret(p2, sizeof p2);
            if (!p1[0]) { vga_puts_col("A root password is required.\n", VGA_YELLOW, VGA_BLACK); continue; }
            if (!k_streq(p1, p2)) { vga_puts_col("They do not match, try again.\n", VGA_YELLOW, VGA_BLACK); continue; }
            break;
        }
        users_random_salt(salt); acct_make_hash(p1, salt, 2048, c.root_hash);
        for (;;) {
            prompt("Your user name (empty = no ordinary user): ", in, sizeof in);
            if (in[0] == 0) break;
            if (!acct_valid_name(in) || k_streq(in, "root")) { vga_puts_col("Lowercase letters, digits, '_' and '-', starting with a letter; not root.\n", VGA_YELLOW, VGA_BLACK); continue; }
            k_strcpy(c.user_name, in);
            prompt("Full name (optional): ", c.user_full, sizeof c.user_full);
            for (;;) {
                vga_puts_col("Password for the user: ", VGA_LIGHT_CYAN, VGA_BLACK); agni_readsecret(p1, sizeof p1);
                vga_puts_col("Retype it: ", VGA_LIGHT_CYAN, VGA_BLACK); agni_readsecret(p2, sizeof p2);
                if (!p1[0]) { vga_puts_col("A password is required.\n", VGA_YELLOW, VGA_BLACK); continue; }
                if (!k_streq(p1, p2)) { vga_puts_col("They do not match, try again.\n", VGA_YELLOW, VGA_BLACK); continue; }
                break;
            }
            users_random_salt(salt); acct_make_hash(p1, salt, 2048, c.user_hash);
            c.user_admin = yes("May this user administer the system with aegis (group wheel)? [Y/n]: ", true);
            break;
        }
        k_memset(p1, 0, sizeof p1); k_memset(p2, 0, sizeof p2);
    }

    // 7. plan + confirmation
    inst_plan_t pl;
    if (installer_plan(&c, &pl) != 0) return 1;                     // the reason was already printed
    char sz[24], s2[24];
    blk_size_str(pl.esp_sectors * 512, sz, sizeof sz);
    blk_size_str(pl.data_sectors * 512, s2, sizeof s2);
    vga_puts_col("\nStep 7/7: confirm\n", VGA_WHITE, VGA_BLACK);
    say("  disk         : "); say(c.dev->name); say("  ("); say(c.dev->model); say(")\n");
    say("  kernel       : vesperkrnl (x86_64)\n");
    say("  time zone    : "); say(c.timezone[0] ? c.timezone : "UTC"); say("\n");
    say("  boot mode    : "); say(c.fw == INST_FW_UEFI ? "UEFI, GPT\n" : "BIOS, MBR\n");
    say("  host name    : "); say(c.hostname); say("\n");
    say("  accounts     : root (password set)"); if (c.user_name[0]) { say(", "); say(c.user_name); say(c.user_admin ? " (administrator)" : " (ordinary user)"); } say("\n");
    say("  boot loader  : VesperBoot ("); say(c.fw == INST_FW_UEFI ? "\\EFI\\BOOT\\BOOTX64.EFI" : "MBR + stage 2"); say(")\n");
    say("  partition 1  : "); say(sz); say(" FAT32 boot partition (/BOOT/vesperkrnl, vesperboot.conf)\n");
    say("  partition 2  : "); say(s2); say(" VESPER DATA = MFS volume (copy-on-write, snapshots; /boot/vesperkrnl/MFS.conf)\n");
    vga_puts_col("\nALL DATA ON THIS DISK WILL BE ERASED.\n", VGA_LIGHT_RED, VGA_BLACK);
    char want[48];
    k_snprintf(want, sizeof want, "Type the disk name (%s) to continue: ", c.dev->name);
    prompt(want, in, sizeof in);
    if (!k_streq(in, c.dev->name)) { say("Names did not match. Nothing was written.\n"); return 1; }

    // go
    c.mfs_bitmap = storage_spare_bitmap();                           // /usr (the live volume) stays mounted while the target is formatted
    c.mfs_clock = storage_clock;
    rtc_time_t t;
    rtc_read(&t);
    c.year = t.year; c.month = t.month; c.day = t.day; c.hour = t.hour; c.min = t.min; c.sec = t.sec;

    say("\n");
    int r = installer_run(&c);
    if (r) {
        vga_puts_col("\nInstallation FAILED. The disk may be left partly written and unbootable; run the installer again.\n", VGA_LIGHT_RED, VGA_BLACK);
        return 1;
    }
    vga_puts_col("\nVesperOS 1 is installed. ", VGA_LIGHT_GREEN, VGA_BLACK);
    say("Remove the installation media, then type 'reboot'.\n");
    if (c.fw == INST_FW_UEFI)
        say("If the firmware does not list the disk, pick \"UEFI: <disk>\" in its boot menu; Secure Boot must be off (VesperBoot is unsigned).\n");
    return 0;
}
