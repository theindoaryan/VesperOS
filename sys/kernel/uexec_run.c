// SPDX-License-Identifier: BSD-3-Clause
// running a user program from the shell: the kernel side of the syscalls (console, files, clock) and the run-to-completion loop
#include "uexec.h"
#include "twsh.h"
#include "string.h"
#include "vga.h"

#if defined(__x86_64__) && !defined(HOST_TEST)
#include "syscall.h"
#include "vfs.h"
#include "users.h"
#include "agni_init.h"
#include "storage_mount.h"
#include "../net/netutil.h"

extern void arch_user_init(void);
extern int  arch_user_run(uproc_t *p, const usys_host_t *h);
extern void arch_user_set_fs_hook(void (**hook)(u64));

static int h_console_write(const char *buf, int len) { for (int i = 0; i < len; i++) vga_putc(buf[i]); return len; }

static char linebuf[160]; static int line_len, line_pos;
static int h_console_read(char *buf, int max) {
    if (line_pos >= line_len) {
        int n = agni_readline(linebuf, sizeof linebuf - 1);
        if (n < 0) return 0;
        linebuf[n] = '\n'; line_len = n + 1; line_pos = 0;
    }
    int n = 0; while (n < max && line_pos < line_len) buf[n++] = linebuf[line_pos++];
    return n;
}

static vfs_node_t *open_nodes[UP_FDS];
static int h_file_open(const char *path, u64 *handle, u64 *size) {
    vfs_node_t *n = vfs_resolve(vfs_root(), path);
    if (!n) return -ENOENT;
    if (n->type != VFS_FILE) return -EACCES;
    u32 mode, uid, gid, nl; u64 sz, mt;
    if (vfs_stat(n, &mode, &uid, &gid, &nl, &sz, &mt) == 0 && !user_may(uid, gid, mode, 4)) return -EACCES;
    int slot = -1; for (int i = 0; i < UP_FDS; i++) if (!open_nodes[i]) { slot = i; break; }
    if (slot < 0) return -EIO;
    open_nodes[slot] = n; *handle = (u64)slot; *size = vfs_size(n);
    return 0;
}
static int h_file_read(u64 handle, u64 off, void *buf, u32 len) { return handle < UP_FDS && open_nodes[handle] ? vfs_read(open_nodes[handle], (u32)off, buf, len) : -EBADF; }
static u64 h_time_ms(void) { return net_time_ms(); }
static u64 h_wall_s(void) { return storage_clock(); }
static const char *h_hostname(void) { return agni_hostname(); }

static usys_host_t host = { h_console_write, h_console_read, h_file_open, h_file_read, h_time_ms, h_wall_s, h_hostname, NULL };
bool uexec_supported(void) { return true; }

int uexec_run(const u8 *elf, u32 len, const char *const *argv, u32 uid, u32 gid) {
    static uproc_t proc;
    char userenv[40], homeenv[56];
    k_strcpy(userenv, "USER="); k_strcat(userenv, user_current());
    k_strcpy(homeenv, "HOME="); { int ui = acct_find_user(users_db(), user_current()); k_strcat(homeenv, ui >= 0 ? users_db()->users[ui].home : "/"); }
    const char *envp[] = { "PATH=/bin:/usr/bin", "TERM=vesperos", userenv, homeenv, NULL };
    arch_user_init();                                      // the frame allocator must know the RAM before the address space is built (it used to be set up inside arch_user_run, too late)
    u32 lo, hi; __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    int r = uexec_load(&proc, elf, len, argv, envp, uid, gid, ((u64)hi << 32) | lo);
    if (r < 0) { vga_puts(argv[0]); vga_puts(": cannot execute: "); vga_puts(uexec_strerror(r)); vga_putc('\n'); return 126; }
    if (!host.set_fs) arch_user_set_fs_hook(&host.set_fs);
    for (int i = 0; i < UP_FDS; i++) open_nodes[i] = NULL;
    line_len = line_pos = 0;
    int st = arch_user_run(&proc, &host);
    if (proc.last_unknown) {
        char n[16]; k_itoa((u32)proc.last_unknown, n, 10);
        vga_puts_col("note: the program called system call ", VGA_YELLOW, VGA_BLACK); vga_puts(n); vga_puts_col(", which VesperOS does not implement yet\n", VGA_YELLOW, VGA_BLACK);
    }
    uexec_free(&proc);
    return st;
}
#else
bool uexec_supported(void) { return false; }
int uexec_run(const u8 *elf, u32 len, const char *const *argv, u32 uid, u32 gid) {
    (void)elf; (void)len; (void)uid; (void)gid;
    vga_puts(argv[0]); vga_puts(": programs in ring 3 need the 64-bit kernel (this is the 32-bit one)\n");
    return 127;
}
#endif
