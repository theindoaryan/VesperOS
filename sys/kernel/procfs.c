// SPDX-License-Identifier: BSD-3-Clause
// /proc and /sys. Files are generated when read (vfs_node_t.gen); /proc/<pid> and /proc/self are directories made on lookup.
// Limits, stated plainly: /proc/<pid>/{cwd,exe} are small text files, not symlinks (the VFS has no virtual symlinks yet); there is no fd/
// directory; /proc/stat has no per-CPU time columns because the kernel does not account CPU time; /proc/interrupts lists the header only.
#include "../include/version.h"
#include "../include/arch.h"
#include "../include/stack.h"
#include "procfs.h"
#include "vfs.h"
#include "string.h"
#include "athenalibc.h"

static procfs_ops_t ops;
void procfs_set_ops(const procfs_ops_t *o) { ops = *o; }

// tiny append-only writer on top of k_snprintf: w(&b, fmt, args...) keeps a running length
typedef struct { char *p; int cap, n; } wr_t;
#define W(w, ...) do { if ((w)->n < (w)->cap - 1) { int _r = k_snprintf((w)->p + (w)->n, (size_t)((w)->cap - (w)->n), __VA_ARGS__); (w)->n += _r < 0 ? 0 : (_r > (w)->cap - (w)->n - 1 ? (w)->cap - (w)->n - 1 : _r); } } while (0)

static u32 kb(u64 bytes) { return (u32)(bytes >> 10); }

static int g_version(const vfs_node_t *n, char *b, int cap) { (void)n; wr_t w = { b, cap, 0 };
    W(&w, "%s version %s-%s (%s) %s\n", VESPER_KERNEL_NAME, VESPER_KERNEL_VERSION, "aether", VESPER_ARCH, VESPER_OS_FULLNAME); return w.n; }
static int g_cmdline(const vfs_node_t *n, char *b, int cap) { (void)n; wr_t w = { b, cap, 0 }; W(&w, "%s\n", ops.cmdline ? ops.cmdline() : ""); return w.n; }
static int g_uptime(const vfs_node_t *n, char *b, int cap) { (void)n; wr_t w = { b, cap, 0 }; u64 ms = ops.uptime_ms ? ops.uptime_ms() : 0;
    W(&w, "%u.%02u %u.%02u\n", (u32)(ms / 1000), (u32)(ms % 1000 / 10), (u32)(ms / 1000), (u32)(ms % 1000 / 10)); return w.n; }     // second value: idle time, not tracked, shown equal
static int g_meminfo(const vfs_node_t *n, char *b, int cap) { (void)n; wr_t w = { b, cap, 0 };
    u64 tot = ops.total_bytes ? ops.total_bytes() : 0, fr = ops.free_bytes ? ops.free_bytes() : 0;
    W(&w, "MemTotal:       %8u kB\nMemFree:        %8u kB\nMemAvailable:   %8u kB\nBuffers:        %8u kB\nCached:         %8u kB\nSwapTotal:      %8u kB\nSwapFree:       %8u kB\n",
      kb(tot), kb(fr), kb(fr), 0u, 0u, 0u, 0u); return w.n; }
static int g_cpuinfo(const vfs_node_t *n, char *b, int cap) { (void)n; wr_t w = { b, cap, 0 }; char brand[49] = "", vend[13] = "";
    if (ops.cpu_brand) ops.cpu_brand(brand);
    if (ops.cpu_vendor) ops.cpu_vendor(vend);
    W(&w, "processor\t: 0\nvendor_id\t: %s\nmodel name\t: %s\ncpu cores\t: 1\nflags\t\t: fpu sse sse2 lm\n", vend, brand[0] ? brand : "unknown"); return w.n; }
static int g_mounts(const vfs_node_t *n, char *b, int cap) { (void)n; wr_t w = { b, cap, 0 };
    W(&w, "mfs / mfs %s 0 0\nproc /proc proc rw 0 0\nsysfs /sys sysfs rw 0 0\n", ops.root_is_persistent && ops.root_is_persistent() ? "rw" : "rw,ram"); return w.n; }
static int g_filesystems(const vfs_node_t *n, char *b, int cap) { (void)n; wr_t w = { b, cap, 0 }; W(&w, "nodev\tproc\nnodev\tsysfs\n\tmfs\n\tfat32\n"); return w.n; }
static int g_stat(const vfs_node_t *n, char *b, int cap) { (void)n; wr_t w = { b, cap, 0 }; int procs = 0;
    for (int i = 0; i < ops.nslots; i++) { int pid, ppid; char st; char nm[16]; u32 u, g; u64 pg; char cwd[128]; if (ops.task_at(i, &pid, &ppid, &st, nm, &u, &g, &pg, cwd)) procs++; }
    W(&w, "cpu  0 0 0 0 0 0 0 0 0 0\ncpu0 0 0 0 0 0 0 0 0 0 0\nintr 0\nctxt 0\nbtime %u\nprocesses %d\nprocs_running 1\nprocs_blocked 0\n", (u32)(ops.boot_epoch ? ops.boot_epoch() : 0), procs); return w.n; }
static int g_interrupts(const vfs_node_t *n, char *b, int cap) { (void)n; wr_t w = { b, cap, 0 }; W(&w, "           CPU0\n"); return w.n; }
static int g_netdev(const vfs_node_t *n, char *b, int cap) { (void)n; wr_t w = { b, cap, 0 };
    W(&w, "Inter-|   Receive                                                |  Transmit\n face |bytes    packets errs drop fifo frame compressed multicast|bytes    packets errs drop fifo colls carrier compressed\n"); return w.n; }

// ---- /proc/<pid>/..., /proc/self/...   ctx of a file = which of the three it is (0 status, 1 stat, 2 cmdline, 3 cwd, 4 exe); its parent's ctx = pid (-1 = self)
static int find_task(long pid, int *ppid, char *st, char nm[16], u32 *u, u32 *g, u64 *pg, char cwd[128]) {
    if (pid < 0) pid = ops.cur_pid ? ops.cur_pid() : 0;
    for (int i = 0; i < ops.nslots; i++) { int p; if (ops.task_at(i, &p, ppid, st, nm, u, g, pg, cwd) && p == pid) return 1; }
    return 0;
}
static int g_pidfile(const vfs_node_t *n, char *b, int cap) {
    wr_t w = { b, cap, 0 }; int ppid = 0; char st = 'R', nm[16] = "kernel"; u32 u = 0, g = 0; u64 pg = 0; char cwd[128] = "/";
    long pid = n->parent ? n->parent->ctx : 0;
    long real = pid < 0 ? (ops.cur_pid ? ops.cur_pid() : 0) : pid;
    if (!find_task(pid, &ppid, &st, nm, &u, &g, &pg, cwd) && real != 0) return -2;        // the process went away
    switch (n->ctx) {
    case 0: W(&w, "Name:\t%s\nState:\t%c\nPid:\t%d\nPPid:\t%d\nUid:\t%u\nGid:\t%u\n", nm, st, (int)real, ppid, u, g); (void)pg; break;
    case 1: W(&w, "%d (%s) %c %d 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n", (int)real, nm, st, ppid); break;
    case 2: W(&w, "%s", nm); break;
    case 3: W(&w, "%s\n", cwd); break;
    case 4: W(&w, "/proc/%d/exe is not available: %s\n", (int)real, nm); break;
    }
    return w.n;
}
#define NSLOT 6                                                  // directories /proc/<pid> that can be open at once; the last lookup wins a slot
static vfs_node_t *slot_dir[NSLOT], *self_dir;
static int next_slot;
static void make_children(vfs_node_t *d) {
    static const char *const names[] = { "status", "stat", "cmdline", "cwd", "exe" };
    for (int i = 0; i < 5; i++) { vfs_node_t *f = vfs_mkgen(d, names[i], g_pidfile); if (f) f->ctx = i; }
}
static vfs_node_t *proc_lookup(vfs_node_t *dir, const char *name) {
    (void)dir;
    if (k_streq(name, "self")) { self_dir->ctx = -1; return self_dir; }
    long pid = 0; if (!*name) return NULL;
    for (const char *p = name; *p; p++) { if (*p < '0' || *p > '9' || pid > 1000000) return NULL; pid = pid * 10 + (*p - '0'); }
    int ppid; char st, nm[16]; u32 u, g; u64 pg; char cwd[128];
    if (!find_task(pid, &ppid, &st, nm, &u, &g, &pg, cwd)) return NULL;
    for (int i = 0; i < NSLOT; i++) if (slot_dir[i]->ctx == pid && slot_dir[i]->name[0] && k_streq(slot_dir[i]->name, name)) return slot_dir[i];
    vfs_node_t *d = slot_dir[next_slot]; next_slot = (next_slot + 1) % NSLOT;
    d->ctx = pid; k_strcpy(d->name, name);
    return d;
}
static int proc_list(vfs_node_t *dir, u32 idx, char *name, size_t namesz) {
    (void)dir; int ppid; char st, nm[16]; u32 u, g; u64 pg; char cwd[128]; int pid;
    if ((int)idx >= ops.nslots || !ops.task_at((int)idx, &pid, &ppid, &st, nm, &u, &g, &pg, cwd)) return 0;
    k_snprintf(name, namesz, "%d", pid); return 1;
}

// ---- /sys: kernel and device facts, one value per file
static int g_sys_osrelease(const vfs_node_t *n, char *b, int cap) { (void)n; wr_t w = { b, cap, 0 }; W(&w, "%s\n", VESPER_KERNEL_TAG); return w.n; }
static int g_sys_ostype(const vfs_node_t *n, char *b, int cap)    { (void)n; wr_t w = { b, cap, 0 }; W(&w, "%s\n", VESPER_KERNEL_NAME); return w.n; }
static int g_sys_codename(const vfs_node_t *n, char *b, int cap)  { (void)n; wr_t w = { b, cap, 0 }; W(&w, "%s\n", VESPER_CODENAME); return w.n; }
static int g_sys_arch(const vfs_node_t *n, char *b, int cap)      { (void)n; wr_t w = { b, cap, 0 }; W(&w, "%s\n", VESPER_ARCH); return w.n; }
static int g_sys_stack(const vfs_node_t *n, char *b, int cap)     { (void)n; wr_t w = { b, cap, 0 }; W(&w, "%u\n", (u32)KSTACK_BYTES); return w.n; }
static int g_sys_maxram(const vfs_node_t *n, char *b, int cap)    { (void)n; wr_t w = { b, cap, 0 }; W(&w, "%u\n", 16u * 1024u * 1024u); return w.n; }     // kB: the 16 GiB limit

void procfs_init(void) {
    vfs_node_t *p = vfs_dir_proc, *s = vfs_dir_sys;
    if (!p || !s) return;
    vfs_mkgen(p, "cpuinfo", g_cpuinfo); vfs_mkgen(p, "meminfo", g_meminfo); vfs_mkgen(p, "uptime", g_uptime); vfs_mkgen(p, "version", g_version);
    vfs_mkgen(p, "cmdline", g_cmdline); vfs_mkgen(p, "mounts", g_mounts); vfs_mkgen(p, "filesystems", g_filesystems);
    vfs_mkgen(p, "stat", g_stat); vfs_mkgen(p, "interrupts", g_interrupts);
    vfs_node_t *net = vfs_mkdir(p, "net"); if (net) vfs_mkgen(net, "dev", g_netdev);
    self_dir = vfs_mkdir(p, "self"); if (self_dir) { self_dir->ctx = -1; make_children(self_dir); }
    for (int i = 0; i < NSLOT; i++) {                              // private pool: not children of /proc, only reachable through lookup
        vfs_node_t *d = vfs_mkdir(p, "0"); if (!d) break;
        p->child_count--;                                          // take it out of the listing again: proc_lookup hands it out on demand
        d->name[0] = 0; d->parent = p; slot_dir[i] = d; make_children(d);
    }
    p->lookup = proc_lookup; p->list = proc_list;
    vfs_node_t *k = vfs_mkdir(s, "kernel");
    if (k) { vfs_mkgen(k, "osrelease", g_sys_osrelease); vfs_mkgen(k, "ostype", g_sys_ostype); vfs_mkgen(k, "codename", g_sys_codename);
             vfs_mkgen(k, "arch", g_sys_arch); vfs_mkgen(k, "kernel_stack_bytes", g_sys_stack); vfs_mkgen(k, "max_ram_kb", g_sys_maxram); }
}
