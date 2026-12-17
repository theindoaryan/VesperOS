// SPDX-License-Identifier: BSD-3-Clause
#include "../include/version.h"
#include "../include/arch.h"
#include "twsh.h"
#include "twsh_script.h"
#include "aegis.h"
#include "man.h"
#include "svcdef.h"
void vespfetch_main(void);
#include "timezones.h"
#include "pager.h"
#include "uexec.h"
#include "sha256.h"
#include "../net/netutil.h"
#include "vga.h"
#include "vfs.h"
#include "power.h"
#include "modules.h"
#include "services.h"
#include "string.h"
#include "athenalibc.h"
#include "rtc.h"
#include "../drivers/hid.h"
#include "../drivers/ps2mouse.h"
#include "../drivers/pci.h"
#include "../drivers/usb_uhci.h"
#include "../drivers/xhci.h"
#include "../drivers/diskdetect.h"
#include "../drivers/blk.h"
#include "../drivers/ahci.h"
#include "../drivers/nvme.h"
#include "installer.h"
#include "storage_mount.h"
#include "init.h"
#include "agni_init.h"
#include "../net/dhcp.h"
#include "vpkg_cmd.h"
#include "netfetch.h"
#include "../net/tcpnet.h"
#include "multiboot2.h"
#include "../net/hespernetd.h"
#include "../net/netcmd.h"
#include "../net/netutil.h"
#include "mfs.h"
#include "users.h"
#include "../include/io.h"

u32 g_uptime_ticks = 0;
extern mb2_info_t g_mb2;

#define LINE_MAX 160
#define ARGV_MAX 12

static vfs_node_t *cwd;
static int cmd_status;                       // exit status of the command that ran last: errors print "name: message" and set it
#define ERRS(str) (cmd_status = 1, vga_puts(str))
static bool want_logout;
static twsh_env_t tw_env;

vfs_node_t *agni_cwd(void) { return cwd; }
void shell_set_cwd(vfs_node_t *dir) { cwd = dir; }

void shell_pump_input(void) {
    hid_poll_all();
    usb_uhci_poll();
    xhci_poll();
    hespernetd_poll();              // network manager: RX, link, DHCP timers
    tcpnet_poll();                  // TCP: ACKs, retransmit timers, queued data
    netcmd_async_notice();          // announce a DHCP lease that arrives after the boot wait
    g_uptime_ticks++;
}

static char blocking_getchar(void) {
    char c;
    while ((c = hid_getchar()) == 0) shell_pump_input();
    return c;
}

static int read_line(char *buf, int max) {
    int len = 0;
    while (1) {
        char c = blocking_getchar();
        if (c == '\n') { buf[len] = 0; vga_putc('\n'); return len; }
        if (c == '\b') {
            if (len > 0) { len--; vga_putc('\b'); vga_putc(' '); vga_putc('\b'); }
            continue;
        }
        if (c >= 32 && c < 127 && len < max - 1) {
            buf[len++] = c;
            vga_putc(c);
        }
    }
}

// like read_line but nothing is echoed: passwords
static int read_secret(char *buf, int max) {
    int len = 0;
    for (;;) {
        char c = blocking_getchar();
        if (c == '\n') { buf[len] = 0; vga_putc('\n'); return len; }
        if (c == '\b') { if (len > 0) len--; continue; }
        if (c >= 32 && c < 127 && len < max - 1) buf[len++] = c;
    }
}

int agni_readline(char *buf, int max) { return read_line(buf, max); }
int agni_readsecret(char *buf, int max) { return read_secret(buf, max); }

static void print_prompt(void) {
    char path[128];
    vfs_path(cwd, path, sizeof(path));
    u8 user_color = user_current_is_root() ? VGA_LIGHT_RED : VGA_LIGHT_GREEN;
    vga_puts_col(user_current(), user_color, VGA_BLACK);
    vga_puts_col("@", VGA_LIGHT_GREEN, VGA_BLACK);
    vga_puts_col(agni_hostname(), VGA_LIGHT_GREEN, VGA_BLACK);
    vga_puts_col(path, VGA_LIGHT_CYAN, VGA_BLACK);
    vga_puts_col(user_current_is_root() ? " # " : " $ ", VGA_WHITE, VGA_BLACK);
}

static void print_module_line(const char *name, const char *desc, bool loaded) {
    vga_puts_col(loaded ? "[on ] " : "[off] ", loaded ? VGA_LIGHT_GREEN : VGA_WHITE, VGA_BLACK);
    vga_puts(name);
    vga_puts(" - ");
    vga_puts(desc);
    vga_putc('\n');
}

static void print_service_line(const char *name, const char *desc, bool started) {
    vga_puts_col(started ? "[on ] " : "[off] ", started ? VGA_LIGHT_GREEN : VGA_WHITE, VGA_BLACK);
    vga_puts(name);
    vga_puts(" - ");
    vga_puts(desc);
    if (init_is_enabled(name)) vga_puts_col("  [enabled at boot]", VGA_WHITE, VGA_BLACK);
    vga_putc('\n');
}


static void print_user_line(const char *name, bool is_root, bool is_current) {
    vga_puts_col(is_current ? "* " : "  ", VGA_LIGHT_CYAN, VGA_BLACK);
    vga_puts_col(name, is_root ? VGA_LIGHT_RED : VGA_LIGHT_GREEN, VGA_BLACK);
    if (is_root) vga_puts(" (root)");
    vga_putc('\n');
}

static void print_usb_line(const char *l) { vga_puts(l); vga_putc('\n'); }

static void cmd_lsusb(int argc, char **argv) {
    bool verbose = argc > 1 && k_streq(argv[1], "-v");
    if (!xhci_present()) { ERRS("lsusb: no xHCI controller running\n"); return; }
    char line[120];
    int n = 0;
    for (int i = 0; xhci_dev_line(i, line, sizeof line); i++) {
        n++;
        vga_puts_col(line, VGA_LIGHT_CYAN, VGA_BLACK);
        vga_putc('\n');
        if (verbose) xhci_dev_dump(i, print_usb_line);
    }
    if (n == 0) ERRS("lsusb: nothing plugged into the xHCI root ports\n");
    if (verbose || n == 0) xhci_diag_lines(print_usb_line);
}

static void cmd_help(void) {
    vga_puts(
        "Commands:\n"
        "  help                       this text\n"
        "  clear                      clear the screen\n"
        "  echo <text>                print text\n"
        "  pwd                        print working directory\n"
        "  ls [dir]                   list a directory\n"
        "  cd <dir>                   change directory ( .. and / work)\n"
        "  cat <file>                 print a file's contents\n"
        "  mkdir <name>               create a directory\n"
        "  uname                      kernel/version info\n"
        "  mouse                      show current PS/2 / USB HID mouse state\n"
        "  whoami / adduser / su / users   user bookkeeping (no real auth)\n"
        "  lsdisk [-v]                list storage controllers and disks (SATA/NVMe); -v = driver probe log\n"
        "  lsusb [-v]                 usb devices on the xHCI ports; -v = descriptors in hex\n"
        "  blkdump <disk> <lba> [n]   hex-dump sectors (read-only), e.g. blkdump nvme0n1 0\n"
        "  vpkg repo|update|search|info|install|remove|verify|rollback|list   packages: vpkg install <name | file.vpk>\n"
        "  install-vesper             install VesperOS to a disk (64-bit or 32-bit, UEFI or BIOS)\n"
        "  install-vesper --status    show installer payload / firmware / CPU capability\n"
        "  install-vesper --packages  old behaviour: packages + RAM-only MFS image\n"
        "  agni list                 list modules, features, services\n"
        "  agni conf [create]        init settings in effect / write a template /etc/agni/rc.conf\n"
        "  agni enable <name>        enable a module or feature\n"
        "  agni disable <name>       disable a module or feature\n"
        "  agni enable <service>     start a service now and at every boot (modules/features: enable too)\n"
        "  agni disable <service>    stop a service and remove it from boot\n"
        "  agni stop <service>       stop a service for this session only\n"
        "  ls [-l] [path]  cd <path>  cat <file>  mkdir <path>  touch <file>  rm <path>  mv <a> <b>  ln -s <target> <name>  stat <path>\n"
        "  echo text > file           write a file (>> appends).   the root volume is saved after every command; sync/commit forces it\n"
        "  mfs info|snap|snaps|rollback|delsnap|check   the copy-on-write root filesystem\n"
        "  wget <http://url> [file]   download over TCP (http only; no TLS yet)      tcpstat   TCP sockets and counters\n"
        "  vpkg list                  list the built-in packages and what is installed\n"
        "  vpkg install <name>        install a package into /bin\n"
        "  vpkg remove <name>         remove a package from /bin\n"
        "  start_wm                   launch Solar Display Manager (SDM)\n"
        "  <program name>             run an installed program from /bin\n"
        "  reboot / halt / poweroff / shutdown [-h|-p|-r]\n"
        "  date                       the time, in the zone from /etc/timezone\n"
        "  volume list | info system  named volumes and their snapshots (see man volume)\n"
        "  fsck.mfs                   check every block checksum of the root volume\n"
        "  crashtest yes              deliberately fault the kernel (shows the x86_64 crash dump)\n"
    );
    vga_puts("Networking:\n");
    vga_puts(NETCMD_HELP);
}

static void vfs_err(const char *who, int r) {
    cmd_status = 1;
    vga_puts(who); vga_puts(": ");
    switch (r) {
        case -2:  vga_puts("no such file or directory"); break;
        case -5:  vga_puts("I/O error (the volume was rolled back to its last commit if it was damaged)"); break;
        case -17: vga_puts("already exists"); break;
        case -18: vga_puts("cannot move between the volume and the built-in RAM entries"); break;
        case -20: vga_puts("not a directory"); break;
        case -21: vga_puts("is a directory"); break;
        case -22: vga_puts("invalid argument"); break;
        case -28: vga_puts("no space left on the volume"); break;
        case -30: ERRS("read-only: a built-in RAM entry, not on the MFS volume"); break;
        case -36: vga_puts("name too long"); break;
        case -39: vga_puts("directory not empty"); break;
        case -117: vga_puts("checksum error: the volume has damaged data (run 'mfs check')"); break;
        default:  vga_puts("failed (error "); vga_put_dec((u32)(-r)); vga_putc(')'); break;
    }
    vga_putc('\n');
    mfs_t *m = vfs_mfs();
    if (m && m->tainted) mfs_abort(m);                    // a half-applied operation must never reach the disk
}

// does the current user have `want` (4 read, 2 write, 1 execute) on this node? built-in RAM entries are world readable, root writable
static bool may(vfs_node_t *n, u32 want) {
    u32 mode, uid, gid, nl; u64 size, mt;
    if (!n || vfs_stat(n, &mode, &uid, &gid, &nl, &size, &mt)) return true;
    return user_may(uid, gid, mode, want);
}
static bool denied(const char *who, const char *what) {
    vga_puts(who); vga_puts(": "); vga_puts(what); vga_puts(": permission denied\n"); cmd_status = 1; return true;
}

// "dir/name" -> directory node + final component
static bool split_path(const char *path, vfs_node_t **dir, char *name, size_t namesz) {
    const char *slash = NULL;
    for (const char *q = path; *q; q++) if (*q == '/') slash = q;
    if (!slash) { *dir = cwd; }
    else {
        char d[160]; size_t dl = (size_t)(slash - path);
        if (dl == 0) k_strcpy(d, "/");
        else { if (dl >= sizeof d) return false; k_memcpy(d, path, dl); d[dl] = 0; }
        *dir = vfs_resolve(cwd, d);
        if (!*dir) return false;
        path = slash + 1;
    }
    size_t nl = k_strlen(path);
    if (nl == 0 || nl >= namesz) return false;
    k_memcpy(name, path, nl + 1);
    return (*dir)->type == VFS_DIR;
}

static void cmd_ls(int argc, char **argv) {
    bool lflag = false; const char *path = NULL;
    for (int i = 1; i < argc; i++) { if (k_streq(argv[i], "-l")) lflag = true; else path = argv[i]; }
    vfs_node_t *dir = path ? vfs_resolve(cwd, path) : cwd;
    if (!dir || dir->type != VFS_DIR) { ERRS("ls: no such directory\n"); return; }
    if (!may(dir, 4)) { denied("ls", path ? path : "."); return; }
    u32 ck = 0; char nm[VFS_MAX_NAME]; vfs_type_t t;
    while (vfs_readdir(dir, &ck, nm, sizeof nm, &t)) {
        u8 color = (t == VFS_DIR) ? VGA_LIGHT_BLUE : (t == VFS_PROGRAM) ? VGA_LIGHT_GREEN : VGA_WHITE;
        if (lflag) {
            vfs_node_t *c = vfs_find_child(dir, nm);
            u32 mode = 0, uid = 0, gid = 0, nl = 0; u64 size = 0, mt = 0;
            if (c) vfs_stat(c, &mode, &uid, &gid, &nl, &size, &mt);
            char ml[11]; static const char rw[] = "rwxrwxrwx";
            ml[0] = (mode & 0170000) == 0040000 ? 'd' : '-';
            for (int k = 0; k < 9; k++) ml[1 + k] = (mode & (0400 >> k)) ? rw[k] : '-';
            ml[10] = 0;
            vga_puts(ml); vga_putc(' '); vga_put_dec(nl); vga_putc(' '); vga_put_dec(uid); vga_putc(' '); vga_put_dec(gid); vga_putc(' ');
            vga_put_dec((u32)size); vga_putc(' ');
            vga_puts_col(nm, color, VGA_BLACK); vga_putc('\n');
        } else {
            vga_puts_col(nm, color, VGA_BLACK);
            vga_puts(t == VFS_DIR ? "/  " : "  ");
        }
    }
    if (!lflag) vga_putc('\n');
}

static void cmd_cd(int argc, char **argv) {
    if (argc < 2) { vfs_node_t *h = vfs_resolve(vfs_root(), "/root"); cwd = h ? h : vfs_root(); return; }   // bare cd = home
    vfs_node_t *n = vfs_resolve(cwd, argv[1]);
    if (!n || n->type != VFS_DIR) { ERRS("cd: no such directory\n"); return; }
    cwd = n;
}

static void cmd_cat(int argc, char **argv) {
    if (argc < 2) { ERRS("usage: cat <file>\n"); return; }
    vfs_node_t *n = vfs_resolve(cwd, argv[1]);
    if (!n || n->type != VFS_FILE) { ERRS("cat: no such file\n"); return; }
    if (!may(n, 4)) { denied("cat", argv[1]); return; }
    static char chunk[512];
    u64 off = 0; int r;
    while ((r = vfs_read(n, off, chunk, sizeof chunk - 1)) > 0) {
        for (int i = 0; i < r; i++) if ((u8)chunk[i] < 32 && chunk[i] != '\n' && chunk[i] != '\t') chunk[i] = '.';   // binary-safe
        chunk[r] = 0; vga_puts(chunk); off += (u64)r;
    }
    if (r < 0) vfs_err("cat", r);
}

static void cmd_fileops(int argc, char **argv) {
    const char *c = argv[0];
    vfs_node_t *dir; char name[MFS_NAME_MAX + 1]; int r;
    if (k_streq(c, "touch")) {
        if (argc < 2) { ERRS("usage: touch <file>\n"); return; }
        if (vfs_resolve(cwd, argv[1])) return;
        if (!split_path(argv[1], &dir, name, sizeof name)) { ERRS("touch: no such directory\n"); return; }
        if (!may(dir, 2)) { denied("touch", argv[1]); return; }
        if ((r = vfs_create(dir, name, NULL))) vfs_err("touch", r);
    } else if (k_streq(c, "rm") || k_streq(c, "rmdir")) {
        if (argc < 2) { ERRS("usage: rm <path>\n"); return; }
        if (!split_path(argv[1], &dir, name, sizeof name)) { ERRS("rm: no such file\n"); return; }
        if (!may(dir, 2)) { denied("rm", argv[1]); return; }
        if ((r = vfs_remove(dir, name))) vfs_err("rm", r);
    } else if (k_streq(c, "mv")) {
        if (argc < 3) { ERRS("usage: mv <from> <to>\n"); return; }
        vfs_node_t *od, *nd; char on[MFS_NAME_MAX + 1], nn[MFS_NAME_MAX + 1];
        if (!split_path(argv[1], &od, on, sizeof on)) { ERRS("mv: no such file\n"); return; }
        vfs_node_t *target = vfs_resolve(cwd, argv[2]);
        if (target && target->type == VFS_DIR) { nd = target; k_strcpy(nn, on); }       // mv file dir/ keeps the name
        else if (!split_path(argv[2], &nd, nn, sizeof nn)) { ERRS("mv: no such directory\n"); return; }
        if (!may(od, 2) || !may(nd, 2)) { denied("mv", argv[1]); return; }
        if ((r = vfs_rename(od, on, nd, nn))) vfs_err("mv", r);
    } else if (k_streq(c, "ln")) {
        if (argc < 4 || !k_streq(argv[1], "-s")) { ERRS("usage: ln -s <target> <linkname>\n"); return; }
        if (!split_path(argv[3], &dir, name, sizeof name)) { ERRS("ln: no such directory\n"); return; }
        if (!may(dir, 2)) { denied("ln", argv[3]); return; }
        if ((r = vfs_symlink_on_mfs(dir, name, argv[2]))) vfs_err("ln", r);
    } else if (k_streq(c, "stat")) {
        if (argc < 2) { ERRS("usage: stat <path>\n"); return; }
        vfs_node_t *n = vfs_resolve(cwd, argv[1]);
        if (!n) { ERRS("stat: no such file\n"); return; }
        u32 mode, uid, gid, nl; u64 size, mt;
        if ((r = vfs_stat(n, &mode, &uid, &gid, &nl, &size, &mt))) { vfs_err("stat", r); return; }
        vga_puts("  mode: "); vga_put_dec(mode & 07777); vga_puts("(octal digits as decimal)  uid: "); vga_put_dec(uid);
        vga_puts("  gid: "); vga_put_dec(gid); vga_puts("  links: "); vga_put_dec(nl); vga_puts("  size: "); vga_put_dec((u32)size);
        vga_puts(n->on_mfs ? "  [MFS]\n" : "  [RAM]\n");
    }
}

static void cmd_agni(int argc, char **argv) {
    if (argc < 2) { ERRS("usage: agni <status|list|conf|start|stop|restart|enable|disable> [name]\n"); return; }
    if (k_streq(argv[1], "conf")) { agni_conf_command(argc, argv); return; }

    if (k_streq(argv[1], "list")) {
        vga_puts_col("-- kernel modules --\n", VGA_LIGHT_CYAN, VGA_BLACK);
        module_list(print_module_line);
        vga_puts_col("-- features --\n", VGA_LIGHT_CYAN, VGA_BLACK);
        for (int i = 0; i < agni_feature_count(); i++)
            print_module_line(agni_feature_at(i)->name, agni_feature_at(i)->desc, agni_feature_at(i)->enabled);
        vga_puts_col("-- services --\n", VGA_LIGHT_CYAN, VGA_BLACK);
        services_list(print_service_line);
        { const svcdef_t *dd; int nd = init_service_defs(&dd);
          for (int i = 0; i < nd; i++) if (service_status(dd[i].name) < 0) {
              vga_puts_col("[n/a ] ", VGA_WHITE, VGA_BLACK); vga_puts(dd[i].name); vga_puts(" - "); vga_puts(dd[i].desc);
              vga_puts(init_is_enabled(dd[i].name) ? "  (defined in /services, no program in this kernel yet, enabled)\n" : "  (defined in /services, no program in this kernel yet)\n"); } }
        return;
    }

    if (k_streq(argv[1], "status")) {                       // running now vs. enabled at boot: two different facts
        if (argc < 3) { vga_puts_col("-- services (running / enabled at boot) --\n", VGA_LIGHT_CYAN, VGA_BLACK); services_list(print_service_line); return; }
        int st = service_status(argv[2]);
        if (st < 0) { vga_puts("agni status: no such service (try 'agni list')\n"); return; }
        vga_puts(argv[2]); vga_puts(st ? ": running, " : ": stopped, "); vga_puts(init_is_enabled(argv[2]) ? "enabled at boot\n" : "not enabled at boot\n");
        return;
    }
    if (k_streq(argv[1], "start") || k_streq(argv[1], "restart")) {      // start does NOT enable: only 'agni enable' persists across reboots
        bool re = k_streq(argv[1], "restart");
        if (argc < 3) { ERRS("usage: agni start|restart <service>\n"); return; }
        if (re) service_stop(argv[2]);
        int r = init_start(argv[2]);
        if (r == 1) { vga_puts("service "); vga_puts(argv[2]); vga_puts(re ? " restarted\n" : " started (not enabled at boot: use 'agni enable')\n"); return; }
        if (r == 0) { vga_puts("service already running\n"); return; }
        if (r == -2) { vga_puts("agni: "); vga_puts(argv[2]); vga_puts(" failed to start (see 'hespernetctl log' / 'lsnet' for network)\n"); return; }
        vga_puts("agni: no such service (try 'agni list')\n"); return;
    }

    if (k_streq(argv[1], "smite")) {
        if (argc < 3) { ERRS("usage: agni smite <service>\n"); return; }
        const char *name = argv[2];
        vga_puts_col("note: 'agni smite' is deprecated; 'agni enable <service>' starts it and keeps it enabled at boot\n", VGA_YELLOW, VGA_BLACK);
        int r = service_start(name);
        if (r == 1) { vga_puts("service "); vga_puts(name); vga_puts(" started\n"); return; }
        if (r == 0) { vga_puts("service already running\n"); return; }
        if (r == -2) { vga_puts("agni smite: "); vga_puts(name); vga_puts(" failed to start (see 'hespernetctl log' / 'lsnet' for network)\n"); return; }
        vga_puts("agni smite: no such service (try 'agni list')\n");
        return;
    }

    if (k_streq(argv[1], "stop")) {
        if (argc < 3) { ERRS("usage: agni stop <service>\n"); return; }
        int r = service_stop(argv[2]);
        if (r == 1) { vga_puts("service "); vga_puts(argv[2]); vga_puts(" stopped\n"); return; }
        if (r == 0) { vga_puts("service not running\n"); return; }
        vga_puts("agni stop: no such service (try 'agni list')\n");
        return;
    }

    if (argc < 3) { ERRS("usage: agni enable|disable <name>\n"); return; }
    const char *name = argv[2];
    bool enabling = k_streq(argv[1], "enable");
    bool disabling = k_streq(argv[1], "disable");
    if (!enabling && !disabling) { ERRS("agni: expected enable or disable\n"); return; }

    if (service_status(name) >= 0) {                        // services: start/stop now AND record for boot (init)
        if (enabling) {
            int ir = init_enable(name);
            if (ir == INIT_ENABLED)       { vga_puts("service "); vga_puts(name); vga_puts(" started and enabled at boot\n"); }
            else if (ir == INIT_ALREADY)  { vga_puts("service "); vga_puts(name); vga_puts(" is already enabled and running\n"); }
            else if (ir == INIT_START_FAILED) { vga_puts("agni enable: "); vga_puts(name); vga_puts(" is enabled for boot but failed to start now (see 'hespernetctl log' / 'lsnet' for network)\n"); }
            else vga_puts("agni enable: could not record the service in /var/lib/agni/enabled/ (volume full or I/O error)\n");
        } else {
            int dr = init_disable(name);
            vga_puts("service "); vga_puts(name); vga_puts(dr == 1 ? " stopped and removed from boot\n" : " stopped (it was not enabled at boot)\n");
        }
        return;
    }
    int mr = enabling ? module_enable(name) : module_disable(name);
    if (mr == 1) { vga_puts("module "); vga_puts(name); vga_puts(enabling ? " enabled\n" : " disabled\n"); return; }
    if (mr == 0) { vga_puts("module already in that state\n"); return; }
    if (mr == -2) { vga_puts("that module is builtin and can't be disabled\n"); return; }

    agni_feature_t *f = agni_feature_find(name);
    if (f) { f->enabled = enabling; vga_puts("feature "); vga_puts(name); vga_puts(enabling ? " enabled\n" : " disabled\n"); return; }

    ERRS("agni: no such service, module or feature (try 'agni list')\n");
}

vfs_node_t *vpkg_cwd(void) { return cwd; }

static void cmd_vpkg(int argc, char **argv) {
    if (vpkg2_command(argc, argv)) return;
    ERRS("usage: vpkg <update | search [text] | info <name> | list | install <name|file.vpk> | remove <name>>   (see man vpkg)\n");
}

static void cmd_mouse(void) {
    const ps2mouse_state_t *m = (const ps2mouse_state_t*)hid_mouse_state();
    vga_puts("x="); vga_put_dec((u32)m->x);
    vga_puts(" y="); vga_put_dec((u32)m->y);
    vga_puts(" left="); vga_puts(m->left ? "1" : "0");
    vga_puts(" right="); vga_puts(m->right ? "1" : "0");
    vga_puts(" middle="); vga_puts(m->middle ? "1" : "0");
    vga_putc('\n');
}


// ------------------------------------------------------------------ accounts, su, aegis, man glue

static int dispatch_line_status(int argc, char **argv);
static void dispatch_args(int argc, char **argv);

static void man_put(const char *t, bool heading) { if (heading) vga_puts_col(t, VGA_LIGHT_CYAN, VGA_BLACK); else vga_puts(t); }
static int man_key(void) { return blocking_getchar(); }
// the full-screen pager: needs the cursor keys, and a way to look at the keyboard without waiting
static void pg_put(const char *t, int style) {
    if (style == 1) vga_puts_col(t, VGA_LIGHT_CYAN, VGA_BLACK);
    else if (style == 2) vga_puts_col(t, VGA_BLACK, VGA_LIGHT_GREY);
    else vga_puts(t);
}
static int pg_key_nb(void) { hid_poll_all(); return (unsigned char)hid_getchar(); }
static int pg_key(void) { hid_set_cursor_keys(true); return blocking_getchar(); }
static const pager_env_t pager_env = { 0, 0, pg_put, vga_clear, pg_key, pg_key_nb };
// /usr/share/man/man<S>/<name>.<S> on the volume
static int man_read_page(char section, const char *name, char *buf, int cap) {
    char path[96]; k_strcpy(path, "/usr/share/man/man"); size_t n = k_strlen(path); path[n] = section; path[n + 1] = 0;
    k_strcat(path, "/"); k_strcat(path, name); n = k_strlen(path); path[n] = '.'; path[n + 1] = section; path[n + 2] = 0;
    int got = storage_file_read(path, buf, cap - 1);
    if (got < 0) return -1;
    buf[got] = 0; return got;
}

static int ae_ask(const char *prompt, char *out, int max) { vga_puts(prompt); return read_secret(out, max); }
static u64 ae_now(void) { return net_time_ms(); }
static int ae_run(int argc, char **argv) { return dispatch_line_status(argc, argv); }
static int ae_load(char *buf, int max) { return storage_file_read(AEGIS_CONF_PATH, buf, max); }
static void ae_say(const char *t) { vga_puts(t); }
static const aegis_env_t aegis_env = { ae_ask, ae_now, ae_run, ae_load, ae_say };

static void goto_home(void) {
    int ui = acct_find_user(users_db(), user_current());
    vfs_node_t *h = ui >= 0 ? vfs_resolve(vfs_root(), users_db()->users[ui].home) : NULL;
    cwd = h && h->type == VFS_DIR ? h : vfs_root();
}

static void cmd_id(int argc, char **argv) {
    acct_db_t *db = users_db();
    const char *who = argc > 1 ? argv[1] : user_current();
    int u = acct_find_user(db, who);
    if (u < 0) { ERRS("id: no such user\n"); return; }
    bool only_groups = k_streq(argv[0], "groups");
    if (!only_groups) {
        vga_puts("uid="); vga_put_dec(db->users[u].uid); vga_putc('('); vga_puts(db->users[u].name); vga_puts(") gid="); vga_put_dec(db->users[u].gid);
        int g = acct_find_gid(db, db->users[u].gid); if (g >= 0) { vga_putc('('); vga_puts(db->groups[g].name); vga_putc(')'); }
        vga_puts(" groups=");
    }
    bool first = true;
    for (int g = 0; g < db->ngroups; g++) {
        if (!acct_in_group(db, db->users[u].uid, db->groups[g].gid)) continue;
        if (!first) vga_putc(only_groups ? ' ' : ',');
        first = false;
        if (!only_groups) { vga_put_dec(db->groups[g].gid); vga_putc('('); }
        vga_puts(db->groups[g].name);
        if (!only_groups) vga_putc(')');
    }
    vga_putc('\n');
}

static bool ask_new_password(char *pw, int max) {
    char again[64];
    vga_puts("New password: "); read_secret(pw, max);
    if (!pw[0]) { ERRS("a password is required\n"); return false; }
    vga_puts("Retype password: "); read_secret(again, sizeof again);
    if (!k_streq(pw, again)) { ERRS("the passwords do not match\n"); return false; }
    return true;
}

static void cmd_accounts(int argc, char **argv) {
    acct_db_t *db = users_db();
    const char *c = argv[0];
    u8 salt[8];
    if (k_streq(c, "passwd")) {
        const char *who = argc > 1 ? argv[1] : user_current();
        int u = acct_find_user(db, who);
        if (u < 0) { ERRS("passwd: no such user\n"); return; }
        if (!user_current_is_root()) {
            if (!k_streq(who, user_current())) { denied("passwd", who); return; }
            char old[64]; vga_puts("Current password: "); read_secret(old, sizeof old);
            if (!acct_hash_ok(db->users[u].hash, old)) { ERRS("passwd: wrong password\n"); return; }
        }
        char pw[64]; if (!ask_new_password(pw, sizeof pw)) return;
        users_random_salt(salt); acct_set_password(db, who, pw, salt); k_memset(pw, 0, sizeof pw);
        if (users_save() < 0) ERRS("passwd: could not save the account files\n"); else { vga_puts("password changed for "); vga_puts(who); vga_putc('\n'); }
        return;
    }
    if (!user_current_is_root()) { vga_puts(c); vga_puts(": only root may do that (try: aegis "); vga_puts(c); vga_puts(" ...)\n"); cmd_status = 1; return; }
    if (k_streq(c, "adduser")) {
        bool admin = false; int i = 1;
        if (i < argc && k_streq(argv[i], "-a")) { admin = true; i++; }
        if (i >= argc) { ERRS("usage: adduser [-a] <name>      -a: administrator (group wheel, may use aegis)\n"); return; }
        const char *name = argv[i];
        if (!acct_valid_name(name)) { ERRS("adduser: a name is lowercase letters, digits, '_' and '-', starting with a letter\n"); return; }
        if (acct_find_user(db, name) >= 0) { ERRS("adduser: that user already exists\n"); return; }
        char full[32]; vga_puts("Full name (optional): "); read_line(full, sizeof full);
        char pw[64]; if (!ask_new_password(pw, sizeof pw)) return;
        int r = acct_add_user(db, name, (u32)-1, GID_USERS, full, NULL, NULL);
        if (r < 0) { ERRS(r == -3 ? "adduser: the user table is full\n" : "adduser: failed\n"); return; }
        users_random_salt(salt); acct_set_password(db, name, pw, salt); k_memset(pw, 0, sizeof pw);
        if (admin) acct_add_member(db, "wheel", name);
        int u = acct_find_user(db, name);
        vfs_node_t *home = NULL;
        if (!vfs_resolve(vfs_root(), db->users[u].home)) {
            vfs_node_t *par = vfs_resolve(vfs_root(), "/home");
            if (par && vfs_is_persistent(par)) {
                u32 sv_uid = user_current_uid(), sv_gid = user_current_gid(); vfs_set_cred(db->users[u].uid, db->users[u].gid);
                int mr = vfs_mkdir_on_mfs(par, name, &home); vfs_set_cred(sv_uid, sv_gid);
                if (mr == 0 && home && vfs_mfs()) { mfs_chmod(vfs_mfs(), home->mfs_ino, 040700); mfs_chown(vfs_mfs(), home->mfs_ino, db->users[u].uid, db->users[u].gid); }
            }
        }
        if (users_save() < 0) ERRS("adduser: could not save the account files\n");
        else { vga_puts("added user "); vga_puts(name); vga_puts(admin ? " (administrator)" : ""); vga_puts(", home "); vga_puts(db->users[u].home); vga_putc('\n'); }
        return;
    }
    if (k_streq(c, "deluser")) {
        if (argc < 2) { ERRS("usage: deluser <name>   (the home directory is kept)\n"); return; }
        int r = acct_remove_user(db, argv[1]);
        if (r == -2) { ERRS("deluser: root cannot be removed\n"); return; }
        if (r < 0) { ERRS("deluser: no such user\n"); return; }
        if (users_save() < 0) ERRS("deluser: could not save the account files\n"); else vga_puts("user removed; its files stay where they are\n");
        return;
    }
    if (k_streq(c, "addgroup")) {
        if (argc < 2) { ERRS("usage: addgroup <name>\n"); return; }
        int r = acct_add_group(db, argv[1], (u32)-1);
        if (r) { ERRS(r == -2 ? "addgroup: that group exists\n" : "addgroup: bad name or the table is full\n"); return; }
        users_save(); vga_puts("group added\n"); return;
    }
    if (k_streq(c, "usermod")) {
        if (argc < 4 || !k_streq(argv[1], "-aG")) { ERRS("usage: usermod -aG <group> <user>\n"); return; }
        int r = acct_add_member(db, argv[2], argv[3]);
        if (r) { ERRS("usermod: no such group or user\n"); return; }
        users_save(); vga_puts("added "); vga_puts(argv[3]); vga_puts(" to "); vga_puts(argv[2]); vga_putc('\n'); return;
    }
}

static void cmd_su(int argc, char **argv) {
    acct_db_t *db = users_db();
    const char *target = argc > 1 ? argv[1] : "root";
    int u = acct_find_user(db, target);
    if (u < 0) { ERRS("su: no such user\n"); return; }
    if (!user_current_is_root() && !k_streq(target, user_current())) {
        char pw[64]; vga_puts("Password: "); read_secret(pw, sizeof pw);
        bool ok = acct_hash_ok(db->users[u].hash, pw); k_memset(pw, 0, sizeof pw);
        if (!ok) { ERRS("su: authentication failed\n"); return; }
    }
    user_switch(target); goto_home();
}

static void cmd_chmod_chown(int argc, char **argv) {
    bool is_chmod = k_streq(argv[0], "chmod");
    if (argc < 3) { ERRS(is_chmod ? "usage: chmod <octal mode> <path>\n" : "usage: chown <user>[:<group>] <path>\n"); return; }
    vfs_node_t *n = vfs_resolve(cwd, argv[2]);
    if (!n) { ERRS("no such file\n"); return; }
    u32 mode, uid, gid, nl; u64 size, mt;
    if (!n->on_mfs && !(n->union_dir && n->mfs_ino)) { ERRS("this is a built-in RAM entry\n"); return; }
    if (vfs_stat(n, &mode, &uid, &gid, &nl, &size, &mt)) { ERRS("cannot stat\n"); return; }
    if (!user_current_is_root() && (!is_chmod || uid != user_current_uid())) { denied(argv[0], argv[2]); return; }
    int r;
    if (is_chmod) {
        u32 m = 0; for (const char *p = argv[1]; *p; p++) { if (*p < '0' || *p > '7') { ERRS("chmod: the mode is octal digits, like 640\n"); return; } m = m * 8 + (u32)(*p - '0'); }
        r = mfs_chmod(vfs_mfs(), n->mfs_ino, (mode & ~07777u) | (m & 07777u));
    } else {
        char spec[64]; k_strcpy(spec, argv[1]); char *col = spec; while (*col && *col != ':') col++;
        char *gname = NULL; if (*col) { *col = 0; gname = col + 1; }
        acct_db_t *db = users_db(); u32 nu = uid, ng = gid;
        if (spec[0]) { int ui = acct_find_user(db, spec); if (ui < 0) { ERRS("chown: no such user\n"); return; } nu = db->users[ui].uid; }
        if (gname && *gname) { int gi = acct_find_group(db, gname); if (gi < 0) { ERRS("chown: no such group\n"); return; } ng = db->groups[gi].gid; }
        r = mfs_chown(vfs_mfs(), n->mfs_ino, nu, ng);
    }
    if (r) vfs_err(argv[0], r);
}

// ------------------------------------------------------------------ the scripting host

static int h_run(void *ctx, int argc, char **argv, char *out, int outmax) {
    (void)ctx;
    cmd_status = 0;
    if (out) { vga_capture_t sv = vga_capture_begin(out, outmax); dispatch_args(argc, argv); vga_capture_end(sv); }
    else dispatch_args(argc, argv);
    return cmd_status;
}
static int dispatch_line_status(int argc, char **argv) { return h_run(NULL, argc, argv, NULL, 0); }

static int h_test(void *ctx, const char *path, char kind) {
    (void)ctx;
    vfs_node_t *n = vfs_resolve(cwd, path);
    if (!n) return 0;
    switch (kind) {
        case 'e': return 1;
        case 'f': return n->type != VFS_DIR;
        case 'd': return n->type == VFS_DIR;
        case 'r': return may(n, 4);
        case 'w': return may(n, 2) && (n->on_mfs || n->type == VFS_DIR);
        case 'x': return may(n, 1);
    }
    return 0;
}
static int h_write(void *ctx, const char *path, const char *data, int len, bool append) {
    (void)ctx;
    vfs_node_t *dir, *f; char name[MFS_NAME_MAX + 1]; int r;
    if (!split_path(path, &dir, name, sizeof name)) return -2;
    f = vfs_find_child(dir, name);
    if (!f) { if (!may(dir, 2)) return -13; if ((r = vfs_create(dir, name, &f))) return r; }
    else {
        if (f->type != VFS_FILE || !f->on_mfs) return -30;
        if (!may(f, 2)) return -13;
        if (!append && (r = vfs_truncate(f, 0))) return r;
    }
    r = vfs_write(f, append ? vfs_size(f) : 0, data, (u32)len);
    return r < 0 ? r : 0;
}
static int h_readf(void *ctx, const char *path, char *buf, int max) {
    (void)ctx;
    vfs_node_t *n = vfs_resolve(cwd, path);
    if (!n || n->type != VFS_FILE || !may(n, 4)) return -1;
    return vfs_read(n, 0, buf, (u32)max);
}
static int h_readline(void *ctx, char *buf, int max) { (void)ctx; read_line(buf, max); return 0; }
static void h_puts(void *ctx, const char *t) { (void)ctx; vga_puts(t); }
static const twsh_host_t tw_host = { h_run, h_test, h_write, h_readf, h_readline, h_puts, NULL };

// twsh script.sh [args...]  and  sh script.sh
static int cmd_script(int argc, char **argv) {
    static char text[4096];
    if (argc < 2) { ERRS("usage: twsh <script> [args]     (see man twsh-scripting)\n"); return 2; }
    vfs_node_t *n = vfs_resolve(cwd, argv[1]);
    if (!n || n->type != VFS_FILE) { ERRS("twsh: no such script\n"); return 127; }
    if (!may(n, 4)) { denied("twsh", argv[1]); return 126; }
    int len = vfs_read(n, 0, text, sizeof text - 1);
    if (len < 0) { vfs_err("twsh", len); return 1; }
    text[len] = 0;
    return twsh_run_script(&tw_env, text, argv[1], argc - 2, argv + 2);
}

// run one file as a Ring 3 program. false if it is not an ELF file
static bool exec_node(vfs_node_t *n, const char *what, int argc, char **argv) {
    (void)argc;
    if (!n || n->type != VFS_FILE) return false;
    u8 head[4];
    if (vfs_read(n, 0, head, 4) != 4 || head[0] != 0x7F || head[1] != 'E' || head[2] != 'L' || head[3] != 'F') return false;
    if (!may(n, 4) || !may(n, 1)) { denied(what, "execute"); return true; }
    u32 size = (u32)vfs_size(n);
    static u8 image[256 * 1024];                                           // programs up to 256 KiB for now (the file is read whole)
    if (size > sizeof image) { ERRS("exec: program too large (256 KiB limit for now)\n"); return true; }
    int got = vfs_read(n, 0, image, size);
    if (got < 0 || (u32)got != size) { ERRS("exec: cannot read the program\n"); return true; }
    cmd_status = uexec_run(image, size, (const char *const *)argv, user_current_uid(), user_current_gid());
    return true;
}

// a command name that is an ELF file: run it in ring 3. Looked up as given when it has a '/', else in /bin, /usr/bin, /usr/local/bin
static bool try_elf(int argc, char **argv) {
    vfs_node_t *n = NULL; bool has_slash = false;
    for (const char *q = argv[0]; *q; q++) if (*q == '/') has_slash = true;
    if (has_slash) n = vfs_resolve(cwd, argv[0]);
    else { static const char *dirs[] = { "/usr/bin", "/usr/local/bin", "/bin" }; for (int i = 0; i < 3 && !n; i++) { vfs_node_t *d = vfs_resolve(vfs_root(), dirs[i]); if (d) n = vfs_find_child(d, argv[0]); } }
    return exec_node(n, argv[0], argc, argv);
}

// a command name that is a file starting with "#!": run it as a script. Looked up as given when it has a '/', else in /bin and /usr/bin
static bool try_script(int argc, char **argv) {
    vfs_node_t *n = NULL;
    if (k_strlen(argv[0]) > 0) {
        bool has_slash = false; for (const char *q = argv[0]; *q; q++) if (*q == '/') has_slash = true;
        if (has_slash) n = vfs_resolve(cwd, argv[0]);
        else { vfs_node_t *d = vfs_resolve(vfs_root(), "/usr/bin"); if (d) n = vfs_find_child(d, argv[0]); }
    }
    if (!n || n->type != VFS_FILE) return false;
    char head[3] = { 0, 0, 0 };
    if (vfs_read(n, 0, head, 2) != 2 || head[0] != '#' || head[1] != '!') return false;
    if (!may(n, 4)) { denied(argv[0], "script"); return true; }
    static char text[4096];
    int len = vfs_read(n, 0, text, sizeof text - 1);
    if (len < 0) return false;
    text[len] = 0;
    cmd_status = twsh_run_script(&tw_env, text, argv[0], argc - 1, argv + 1);
    return true;
}

static void run_program(vfs_node_t *prog, int argc, char **argv) {
    prog->run(argc, argv);
}

// ---- the commands built into the kernel appear as programs in the usual directories, so `ls /bin` and PATH-style lookups look like a Unix
static void builtin_stub(int argc, char **argv) {
    if (argc > 0) { const char *b = argv[0]; for (const char *p = argv[0]; *p; p++) if (*p == '/') b = p + 1; argv[0] = (char *)b; }
    dispatch_args(argc, argv);
}
void shell_register_commands(void) {
    static const char *const bin[]    = { "ls", "cat", "cp", "mv", "rm", "mkdir", "rmdir", "touch", "uname", "pwd", "chmod", "chown", "ln", "stat", "sh", "twsh", "sync", "clear", NULL };
    static const char *const sbin[]   = { "reboot", "halt", "poweroff", "shutdown", "kldload", "kldunload", "kldstat", "mfs", "volume", "fsck.mfs", "lsdisk", "agni", NULL };
    static const char *const usrbin[] = { "man", "apropos", "date", "vespfetch", "vpkg", "wget", "id", "whoami", "groups", "su", "aegis", "passwd", "users", "lsusb", "tcpstat", NULL };
    static const char *const usrsbin[]= { "adduser", "deluser", "addgroup", "usermod", "install-vesper", NULL };
    for (int i = 0; bin[i]; i++)     if (!vfs_find_child(vfs_dir_bin, bin[i]))      { vfs_node_t *n = vfs_mkprogram(vfs_dir_bin, bin[i], builtin_stub); if (n) n->shadowable = true; }
    for (int i = 0; sbin[i]; i++)    if (!vfs_find_child(vfs_dir_sbin, sbin[i]))    { vfs_node_t *n = vfs_mkprogram(vfs_dir_sbin, sbin[i], builtin_stub); if (n) n->shadowable = true; }
    for (int i = 0; usrbin[i]; i++)  if (!vfs_find_child(vfs_dir_usrbin, usrbin[i])) { vfs_node_t *n = vfs_mkprogram(vfs_dir_usrbin, usrbin[i], builtin_stub); if (n) n->shadowable = true; }
    for (int i = 0; usrsbin[i]; i++) if (!vfs_find_child(vfs_dir_usrsbin, usrsbin[i])) { vfs_node_t *n = vfs_mkprogram(vfs_dir_usrsbin, usrsbin[i], builtin_stub); if (n) n->shadowable = true; }
}

static void dispatch_args(int argc, char **argv) {
    if (argc == 0) return;
    {   char line[LINE_MAX]; line[0] = 0;
        for (int i = 0; i < argc && k_strlen(line) + k_strlen(argv[i]) + 2 < sizeof line; i++) { if (i) k_strcat(line, " "); k_strcat(line, argv[i]); }
    }

    if (k_streq(argv[0], "help"))  { cmd_help(); return; }
    if (k_streq(argv[0], "clear")) { vga_clear(); return; }
    if (k_streq(argv[0], "pwd"))   { char p[128]; vfs_path(cwd, p, sizeof(p)); vga_puts(p); vga_putc('\n'); return; }
    if (k_streq(argv[0], "ls"))    { cmd_ls(argc, argv); return; }
    if (k_streq(argv[0], "cd"))    { cmd_cd(argc, argv); return; }
    if (k_streq(argv[0], "mkdir")) {
        if (argc < 2) { ERRS("usage: mkdir <path>\n"); return; }
        if (vfs_resolve(cwd, argv[1])) { ERRS("mkdir: already exists\n"); return; }
        vfs_node_t *pd; char nm[MFS_NAME_MAX + 1];
        if (!split_path(argv[1], &pd, nm, sizeof nm)) { ERRS("mkdir: no such directory\n"); return; }
        if (!may(pd, 2)) { denied("mkdir", argv[1]); return; }
        if (vfs_is_persistent(pd)) { int r = vfs_mkdir_on_mfs(pd, nm, NULL); if (r) vfs_err("mkdir", r); return; }
        if (!vfs_mkdir(pd, nm)) ERRS("mkdir: failed (VFS node pool full)\n");
        else vga_puts_col("note: this directory is in the RAM tree and will be gone after a reboot.\n", VGA_YELLOW, VGA_BLACK);
        return;
    }
    if (k_streq(argv[0], "touch") || k_streq(argv[0], "rm") || k_streq(argv[0], "rmdir") || k_streq(argv[0], "mv") ||
        k_streq(argv[0], "ln") || k_streq(argv[0], "stat")) { cmd_fileops(argc, argv); return; }
    if (k_streq(argv[0], "wget")) { netfetch_command(argc, argv); return; }
    if (k_streq(argv[0], "tcpstat")) { netfetch_tcpstat(); return; }
    if (k_streq(argv[0], "sync") || k_streq(argv[0], "commit")) { int r = vfs_sync(); if (r) vfs_err("sync", r); else vga_puts("committed\n"); return; }
    if (k_streq(argv[0], "mfs")) { storage_mfs_command(argc, argv); return; }
    if (k_streq(argv[0], "cat"))   { cmd_cat(argc, argv); return; }
    if (k_streq(argv[0], "uname")) { vga_puts(VESPER_OS_FULLNAME ", kernel " VESPER_KERNEL_TAG " (" VESPER_CODENAME "), " VESPER_ARCH "\n"); return; }
    if (k_streq(argv[0], "mouse")) { cmd_mouse(); return; }
    if (k_streq(argv[0], "agni")) { cmd_agni(argc, argv); return; }
    if (k_streq(argv[0], "vpkg"))  { cmd_vpkg(argc, argv); return; }
    if (k_streq(argv[0], "whoami")) { vga_puts(user_current()); vga_putc('\n'); return; }
    if (k_streq(argv[0], "id") || k_streq(argv[0], "groups")) { cmd_id(argc, argv); return; }
    if (k_streq(argv[0], "adduser") || k_streq(argv[0], "deluser") || k_streq(argv[0], "passwd") || k_streq(argv[0], "addgroup") || k_streq(argv[0], "usermod")) { cmd_accounts(argc, argv); return; }
    if (k_streq(argv[0], "su")) { cmd_su(argc, argv); return; }
    if (k_streq(argv[0], "logout")) { want_logout = true; return; }
    if (k_streq(argv[0], "chmod") || k_streq(argv[0], "chown")) { cmd_chmod_chown(argc, argv); return; }
    if (k_streq(argv[0], "aegis")) { cmd_status = aegis_main(&aegis_env, argc, argv); return; }
    if (k_streq(argv[0], "man") || k_streq(argv[0], "apropos")) {
        static const man_env_t me = { 0, 0, man_put, man_key, &pager_env, man_read_page };
        man_env_t env = me; env.cols = vga_cols(); env.rows = vga_rows();
        hid_set_cursor_keys(true);
        if (k_streq(argv[0], "apropos")) { static char *av[3]; av[0] = "man"; av[1] = "-k"; av[2] = argc > 1 ? argv[1] : ""; cmd_status = man_main(&env, argc > 1 ? 3 : 2, av); return; }
        cmd_status = man_main(&env, argc, argv); hid_set_cursor_keys(false); return;
    }
    if (k_streq(argv[0], "twsh") || k_streq(argv[0], "sh")) { cmd_status = cmd_script(argc, argv); return; }
    if (k_streq(argv[0], "exec")) {                       // exec <program> [args]: run an ELF program (a plain name is searched in /usr/bin too)
        if (argc < 2) { ERRS("usage: exec <program> [args]\n"); return; }
        if (!try_elf(argc - 1, argv + 1)) { ERRS("exec: no such program (or not an ELF file)\n"); cmd_status = 127; }
        return;
    }
    if (k_streq(argv[0], "users")) {
        users_list(print_user_line);
        return;
    }
    if (k_streq(argv[0], "lsusb")) { cmd_lsusb(argc, argv); return; }
    if (k_streq(argv[0], "lsdisk")) {
        disk_detect_scan();
        int n = disk_detect_count();
        bool verbose = argc > 1 && k_streq(argv[1], "-v");
        if (n == 0) ERRS("lsdisk: no storage controllers found on the PCI bus\n");
        else {
            vga_puts_col("controllers: bus:slot.func  vendor:device  kind\n", VGA_LIGHT_CYAN, VGA_BLACK);
            for (int i = 0; i < n; i++) {
                const disk_ctrl_t *c = disk_detect_at(i);
                char line[80];
                k_snprintf(line, sizeof(line), "             %x:%x.%x        %x:%x       %s\n",
                           c->bus, c->slot, c->func, c->vendor_id, c->device_id, disk_ctrl_kind_name(c->kind));
                vga_puts(line);
            }
        }
        vga_puts_col("disks:\n", VGA_LIGHT_CYAN, VGA_BLACK);
        if (blk_count() == 0) vga_puts("  none (drivers: 'agni list' shows ahci/nvme; only AHCI SATA and NVMe are supported)\n");
        for (int i = 0; i < blk_count(); i++) {
            blk_dev_t *d = blk_get(i);
            char sz[24], line[120];
            blk_size_str(d->sectors * d->sector_size, sz, sizeof sz);
            k_snprintf(line, sizeof line, "  %s  %s  %s  (%u-byte sectors)\n", d->name, sz, d->model, d->sector_size);
            vga_puts(line);
        }
        if (verbose || blk_count() == 0) {
            if (blk_log_count()) vga_puts_col("driver probe log:\n", VGA_LIGHT_CYAN, VGA_BLACK);
            for (int i = 0; i < blk_log_count(); i++) { vga_puts("  "); vga_puts(blk_log_at(i)); vga_putc('\n'); }
        }
        return;
    }
    if (k_streq(argv[0], "blkdump")) {
        if (argc < 3) { ERRS("usage: blkdump <disk> <lba> [count 1-8]\n"); return; }
        blk_dev_t *d = blk_find(argv[1]);
        if (!d) { ERRS("blkdump: no such disk (see 'lsdisk')\n"); return; }
        u32 lba = 0, cnt = 1;
        for (const char *q = argv[2]; *q; q++) { if (*q < '0' || *q > '9') { ERRS("blkdump: bad lba\n"); return; } lba = lba * 10 + (u32)(*q - '0'); }
        if (argc > 3) { cnt = 0; for (const char *q = argv[3]; *q; q++) { if (*q < '0' || *q > '9') { ERRS("blkdump: bad count\n"); return; } cnt = cnt * 10 + (u32)(*q - '0'); } }
        if (cnt < 1 || cnt > 8) { ERRS("blkdump: count must be 1..8\n"); return; }
        static u8 buf[8 * 4096];
        int r = blk_read(d, lba, cnt, buf);
        if (r) { ERRS("blkdump: "); vga_puts(blk_strerror(r)); vga_putc('\n'); return; }
        u32 total = cnt * d->sector_size;
        if (total > 512 * 2) { total = 512 * 2; vga_puts("(showing the first 1024 bytes)\n"); }
        static const char hx[] = "0123456789abcdef";
        for (u32 off = 0; off < total; off += 16) {
            char ln[80]; int p = 0;
            ln[p++] = hx[(off >> 8) & 15]; ln[p++] = hx[(off >> 4) & 15]; ln[p++] = hx[off & 15]; ln[p++] = ' '; ln[p++] = ' ';
            for (u32 i = 0; i < 16; i++) { ln[p++] = hx[buf[off + i] >> 4]; ln[p++] = hx[buf[off + i] & 15]; ln[p++] = ' '; }
            ln[p++] = ' ';
            for (u32 i = 0; i < 16; i++) { u8 ch = buf[off + i]; ln[p++] = (ch >= 32 && ch < 127) ? (char)ch : '.'; }
            ln[p++] = '\n'; ln[p] = 0;
            vga_puts(ln);
        }
        return;
    }
    if (k_streq(argv[0], "vespfetch")) { vespfetch_main(); return; }
    if (k_streq(argv[0], "date")) {                       // the RTC keeps UTC; /etc/timezone says how to show it. See timezone(5)
        static const char *const wd[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
        static const char *const mo[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
        char tzn[64] = "UTC"; int n = storage_file_read(TZ_FILE, tzn, sizeof tzn - 1);
        if (n > 0) { tzn[n] = 0; for (int i = 0; tzn[i]; i++) if (tzn[i] == '\n' || tzn[i] == '\r') tzn[i] = 0; } else k_strcpy(tzn, "UTC");
        const tz_zone_t *z = tz_find(tzn); u64 utc = storage_clock(); int dst = 0;
        int off = z ? tz_offset(z, utc, &dst) : 0;
        int y, m, d, h, mi, s, w; tz_civil(utc + (u64)(s64)off * 60, &y, &m, &d, &h, &mi, &s, &w);
        char l[96], o[10]; tz_fmt_offset(off, o);
        k_snprintf(l, sizeof l, "%s %s %2d %02d:%02d:%02d %d  %s%s%s\n", wd[w], mo[m - 1], d, h, mi, s, y, o, z ? " " : "", z ? tzn : "");
        vga_puts(l); if (dst) vga_puts("(daylight saving time is in effect)\n");
        return;
    }
    if (k_streq(argv[0], "kldload") || k_streq(argv[0], "kldunload") || k_streq(argv[0], "kldstat")) { kld_command(argc, argv); return; }
    if (k_streq(argv[0], "volume")) { storage_volume_command(argc, argv); return; }
    if (k_streq(argv[0], "fsck.mfs") || k_streq(argv[0], "fsck")) { char *av[2] = { (char *)"mfs", (char *)"check" }; storage_mfs_command(2, av); return; }
    if (k_streq(argv[0], "reboot")) power_reboot();
    if (k_streq(argv[0], "poweroff")) power_off();
    if (k_streq(argv[0], "shutdown")) {                    // shutdown [-h|-p|-r] [now]: halt is the default, like FreeBSD's
        bool off = false, rb = false;
        for (int i = 1; i < argc; i++) { if (k_streq(argv[i], "-p") || k_streq(argv[i], "-P")) off = true; else if (k_streq(argv[i], "-r")) rb = true; else if (k_streq(argv[i], "-h") || k_streq(argv[i], "now") || k_streq(argv[i], "+0")) ; else { ERRS("usage: shutdown [-h | -p | -r] [now]\n"); cmd_status = 2; return; } }
        if (rb) power_reboot();
        if (off) power_off();
        power_halt();
    }
    if (k_streq(argv[0], "crashtest")) {
        if (argc < 2 || !k_streq(argv[1], "yes")) {
            vga_puts("crashtest deliberately crashes the kernel to prove the exception handler prints a register dump.\n"
                     "Run 'crashtest yes' to proceed. The machine will halt; reboot afterwards.\n");
            return;
        }
        arch_crash_test();
        vga_puts("crashtest: this build (" VESPER_ARCH ") has no exception handler.\n");
        return;
    }
    if (k_streq(argv[0], "halt")) power_halt();
    if (k_streq(argv[0], "install-vesper") && argc > 1 && k_streq(argv[1], "--status")) { installer_status(); return; }
    if (k_streq(argv[0], "install-vesper")) { installer_wizard(); return; }

    if (netcmd_dispatch(argc, argv)) return;     // ifconfig, lsnet, ping, nslookup, hespernetctl

    vfs_node_t *prog = vfs_find_child(vfs_dir_bin, argv[0]);
    if (prog && prog->type == VFS_PROGRAM) { run_program(prog, argc, argv); return; }

    if (try_elf(argc, argv)) return;
    if (try_script(argc, argv)) return;
    vga_puts(argv[0]);
    vga_puts(": command not found (try 'help' or 'vpkg list')\n");
    cmd_status = 127;
}

// asks for a name and password until they are right. Only when some account has a password (installed systems): the live ISO goes straight to root
static void login_session(void) {
    acct_db_t *db = users_db();
    for (;;) {
        char name[USER_NAME_MAX + 8], pw[64];
        vga_puts("\n" VESPER_OS_FULLNAME "\n"); vga_puts(agni_hostname()); vga_puts(" login: ");
        read_line(name, sizeof name);
        vga_puts("Password: "); read_secret(pw, sizeof pw);
        int u = acct_find_user(db, name);
        bool ok = u >= 0 && acct_hash_ok(db->users[u].hash, pw);
        if (u < 0) acct_hash_ok("$vs1$2048$0000000000000000$0000000000000000000000000000000000000000000000000000000000000000", pw);     // same work for a wrong name: no timing tell
        k_memset(pw, 0, sizeof pw);
        if (ok) { user_switch(name); goto_home(); vga_putc('\n'); return; }
        vga_puts_col("Login incorrect\n", VGA_LIGHT_RED, VGA_BLACK);
    }
}

void shell_main(void) {
    static char line[LINE_MAX], acc[2048];
    twsh_init(&tw_env, &tw_host);
    twsh_set(&tw_env, "PATH", "/bin:/usr/bin");
    users_load();
    if (users_have_passwords()) login_session();
    else { user_switch("root"); }
    while (1) {
        twsh_set(&tw_env, "USER", user_current());
        twsh_set(&tw_env, "HOSTNAME", agni_hostname());
        { char hp[64]; int ui = acct_find_user(users_db(), user_current()); k_strcpy(hp, ui >= 0 ? users_db()->users[ui].home : "/"); twsh_set(&tw_env, "HOME", hp); }
        agni_stack_check();
        print_prompt();
        read_line(line, LINE_MAX);
        k_strcpy(acc, line);
        while (twsh_incomplete(acc) && k_strlen(acc) + LINE_MAX + 2 < sizeof acc) {          // an open if/for/quote: ask for the rest
            vga_puts("> "); read_line(line, LINE_MAX);
            k_strcat(acc, "\n"); k_strcat(acc, line);
        }
        if (acc[0]) { cmd_status = 0; twsh_run(&tw_env, acc); }
        {   // commit after every command, one atomic commit, no-op if nothing changed
            int sr = vfs_sync();
            if (sr) { vga_puts_col("warning: could not save to the root volume (", VGA_LIGHT_RED, VGA_BLACK); vga_put_dec((u32)(-sr)); vga_puts("); rolled back to the last good state\n"); mfs_abort(vfs_mfs()); }
        }
        if (tw_env.exiting || want_logout) {
            tw_env.exiting = false; want_logout = false;
            if (users_have_passwords()) { user_switch("root"); login_session(); }
            else vga_puts("this is the only session: use 'reboot' or 'halt' to leave\n");
        }
    }
}
