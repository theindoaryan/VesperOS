// SPDX-License-Identifier: BSD-3-Clause
#ifdef __x86_64__
#include "task.h"
#include "../net/tcpnet.h"
#include "../drivers/hid.h"
#include "tty.h"
#include "uexec.h"
#include "initrd.h"
#include "string.h"
#include "vga.h"
#include "debug.h"
#include "twsh.h"
#include "agni_init.h"
#include "multiboot2.h"
#include "athenalibc.h"
#include "../drivers/ps2kbd.h"

extern mb2_info_t g_mb2;
extern u32 net_time_ms(void);
extern void arch_user_init(void);            // gives the frame allocator the RAM (user.c)
extern void arch_unix_init(void);
extern void arch_unix_set_current(u64 ucr3, u64 ktop, u64 fs_base);
extern void arch_fx_save(void *p);
extern void arch_fx_restore(const void *p);
extern u64  arch_unix_prepare_stack(u64 ktop, const trap_frame_t *tf);
extern void unix_switch_to(u64 *save_old, u64 new_ksp);

static task_t tasks[TASK_MAX];
static task_t *cur;
static u8 kstacks[TASK_MAX][KSTACK_SZ] __attribute__((aligned(16)));
static ofile_t ofiles[128];
static int next_pid = 1;
static u8 exec_buf[1u << 20];

// read-only view of one slot of the task table, for /proc. 0 = the slot is free
int task_info(int slot, int *pid, int *ppid, char *state, char name[16], u32 *uid, u32 *gid, u64 *pages, char cwd[128]) {
    if (slot < 0 || slot >= TASK_MAX || tasks[slot].state == T_FREE) return 0;
    task_t *t = &tasks[slot];
    *pid = t->pid; *ppid = t->ppid; *uid = t->uid; *gid = t->gid; *pages = t->space.pml4 ? 1 : 0;
    *state = t->state == T_RUN ? 'R' : t->state == T_SLEEP ? 'S' : 'Z';
    k_memcpy(name, t->name, 16); name[15] = 0;
    k_memcpy(cwd, t->cwd, 128); cwd[127] = 0;
    return 1;
}
// 1 if no task stack has overflowed. Called from the shell loop and when a task ends; an overflow means memory below the stack was overwritten
int task_stacks_ok(void) {
    for (int i = 0; i < TASK_MAX; i++) if (tasks[i].state != T_FREE && *(u64 *)&kstacks[i][0] != KSTACK_CANARY) return 0;
    return 1;
}
int task_cur_pid(void) { return cur ? cur->pid : 0; }

task_t *task_cur(void) { return cur; }

// ---------------- open files and pipes ----------------
struct pipe { u8 buf[4096]; u32 head, count; int readers, writers; bool used; };
static pipe_t pipes[16];

ofile_t *of_new(int kind) {
    for (int i = 0; i < 128; i++) if (!ofiles[i].refs) { k_memset(&ofiles[i], 0, sizeof ofiles[i]); ofiles[i].kind = kind; ofiles[i].refs = 1; return &ofiles[i]; }
    return 0;
}
void of_ref(ofile_t *f) { f->refs++; }
void of_unref(ofile_t *f) {
    if (!f || --f->refs > 0) return;
    if (f->kind == OF_PIPE_R) { f->pipe->readers--; wakeup(f->pipe); }
    if (f->kind == OF_PIPE_W) { f->pipe->writers--; wakeup(f->pipe); }
    if (f->kind == OF_SOCK && f->sock >= 0) tcp_close(tcpnet(), f->sock);
    if (f->pipe && f->pipe->readers <= 0 && f->pipe->writers <= 0) f->pipe->used = false;
    f->kind = OF_NONE; f->refs = 0;
}
int pipe_create(ofile_t **r, ofile_t **w) {
    pipe_t *p = 0; for (int i = 0; i < 16; i++) if (!pipes[i].used) { p = &pipes[i]; break; }
    if (!p) return -23;
    *r = of_new(OF_PIPE_R); *w = of_new(OF_PIPE_W);
    if (!*r || !*w) { if (*r) of_unref(*r); if (*w) of_unref(*w); return -23; }
    k_memset(p, 0, sizeof *p); p->used = true; p->readers = p->writers = 1;
    (*r)->pipe = (*w)->pipe = p; return 0;
}
int fd_install(task_t *t, ofile_t *f, int min) {
    for (int i = min; i < FD_MAX; i++) if (!t->fd[i]) { t->fd[i] = f; return i; }
    return -24;
}
static long pipe_read(pipe_t *p, u8 *buf, u32 n) {
    while (!p->count) {
        if (p->writers <= 0) return 0;
        sleep_on(p); if (cur->killed) return -4;
    }
    u32 k = n < p->count ? n : p->count;
    for (u32 i = 0; i < k; i++) { buf[i] = p->buf[p->head]; p->head = (p->head + 1) % sizeof p->buf; }
    p->count -= k; wakeup(p); return k;
}
static long pipe_write(pipe_t *p, const u8 *buf, u32 n) {
    u32 done = 0;
    while (done < n) {
        if (p->readers <= 0) return -32;                              // EPIPE
        if (p->count == sizeof p->buf) { sleep_on(p); if (cur->killed) return -4; continue; }
        u32 tail = (p->head + p->count) % sizeof p->buf;
        p->buf[tail] = buf[done++]; p->count++;
        wakeup(p);
    }
    return n;
}
long of_read(ofile_t *f, u8 *buf, u32 n) {
    switch (f->kind) {
    case OF_FILE: { u64 sz = vfs_size(f->node); if (f->off >= sz) return 0; if (n > sz - f->off) n = (u32)(sz - f->off); int r = vfs_read(f->node, f->off, buf, n); if (r > 0) f->off += (u64)r; return r < 0 ? -5 : r; }
    case OF_PIPE_R: return pipe_read(f->pipe, buf, n);
    case OF_TTY: return tty_read(f->vt, buf, n);
    case OF_NULL: return 0;
    case OF_DIR: return -21;
    case OF_SOCK: {                                                       // a TCP connection: blocks (the network keeps running while it waits)
        if (f->sock < 0) return -107;                                     // ENOTCONN
        int r = tcp_read_wait(tcpnet(), f->sock, buf, n, 30000);
        return r > 0 ? r : r == -1 ? 0 : r == 0 ? -110 : -104; }          // data, EOF, ETIMEDOUT, ECONNRESET
    }
    return -9;
}
long of_write(ofile_t *f, const u8 *buf, u32 n) {
    switch (f->kind) {
    case OF_FILE: {
        if (!f->node->on_mfs) return -30;
        if (f->flags & 02000) f->off = vfs_size(f->node);
        int r = vfs_write(f->node, f->off, buf, n); if (r < 0) return r == -28 ? -28 : -5; f->off += (u64)r; return r; }
    case OF_PIPE_W: return pipe_write(f->pipe, buf, n);
    case OF_TTY: return tty_write(f->vt, buf, n);
    case OF_NULL: return n;
    case OF_SOCK: { if (f->sock < 0) return -107; int r = tcp_write_all(tcpnet(), f->sock, buf, n, 30000); return r < 0 ? (r == TCP_E_TIMEDOUT ? -110 : -32) : r; }
    }
    return -9;
}

// ---------------- scheduler ----------------
static int idx_of(task_t *t) { return (int)(t - tasks); }
static void idle_poll(void) { shell_pump_input(); tty_poll(); }

static void switch_to(task_t *me, task_t *next) {
    arch_fx_save(me->fx);
    arch_fx_restore(next->fx);
    arch_unix_set_current(next->space.pml4, next->ktop, next->fs_base);
    cur = next;
    unix_switch_to(&me->ksp, next->ksp);
    // running again: whoever switched to us set cur = me
}
void schedule(void) {
    task_t *me = cur;
    task_t *next = 0;
    for (;;) {
        u32 now = net_time_ms();
        for (int i = 0; i < TASK_MAX; i++) if (tasks[i].state == T_SLEEP && tasks[i].wake_ms && now >= tasks[i].wake_ms) tasks[i].state = T_RUN;
        for (int k = 1; k <= TASK_MAX && !next; k++) { task_t *c = &tasks[(idx_of(me) + k) % TASK_MAX]; if (c->state == T_RUN) next = c; }
        if (next) break;
        idle_poll();
    }
    if (next != me) switch_to(me, next);
    if (cur->killed && cur->state == T_RUN && cur->pid != 1) do_exit_sig(cur->kill_sig);
}
void sleep_on(const void *chan) { cur->chan = chan; cur->state = T_SLEEP; cur->wake_ms = 0; schedule(); cur->chan = 0; }
void wakeup(const void *chan) { for (int i = 0; i < TASK_MAX; i++) if (tasks[i].state == T_SLEEP && tasks[i].chan == chan && !tasks[i].wake_ms) tasks[i].state = T_RUN; }

static task_t *task_alloc(void) {
    for (int i = 0; i < TASK_MAX; i++) if (tasks[i].state == T_FREE) {
        task_t *t = &tasks[i]; k_memset(t, 0, sizeof *t);
        *(u64 *)&kstacks[i][0] = KSTACK_CANARY;                 // the lowest word of the stack: if it ever changes, the stack overflowed
        t->pid = next_pid++; t->ktop = (u64)(uptr)&kstacks[i][KSTACK_SZ];
        t->fx[0] = 0x7F; t->fx[1] = 0x03; t->fx[24] = 0x80; t->fx[25] = 0x1F;           // FCW 0x037F, MXCSR 0x1F80: the power-on defaults
        return t;
    }
    return 0;
}
task_t *task_find(int pid) { for (int i = 0; i < TASK_MAX; i++) if (tasks[i].state != T_FREE && tasks[i].pid == pid) return &tasks[i]; return 0; }

// ---------------- fork / exit / wait / kill ----------------
long do_fork(void) {
    task_t *p = cur, *c = task_alloc();
    if (!c) return -11;
    if (vm_space_clone(&p->space, &c->space)) { c->state = T_FREE; return -12; }
    arch_fx_save(p->fx);
    c->ppid = p->pid; c->vt = p->vt; c->uid = p->uid; c->gid = p->gid;
    k_memcpy(c->fx, p->fx, sizeof c->fx);
    k_memcpy(c->cwd, p->cwd, sizeof c->cwd); k_memcpy(c->name, p->name, sizeof c->name);
    c->brk_start = p->brk_start; c->brk = p->brk; c->mmap_next = p->mmap_next; c->fs_base = p->fs_base;
    for (int i = 0; i < FD_MAX; i++) if ((c->fd[i] = p->fd[i])) of_ref(c->fd[i]);
    trap_frame_t tf = *p->tf; tf.rax = 0;
    c->ksp = arch_unix_prepare_stack(c->ktop, &tf);
    c->state = T_RUN;
    return c->pid;
}
static void finish(int wstatus) __attribute__((noreturn));
static void finish(int wstatus) {
    task_t *t = cur;
    for (int i = 0; i < FD_MAX; i++) if (t->fd[i]) { of_unref(t->fd[i]); t->fd[i] = 0; }
    vm_space_free(&t->space);
    t->wstatus = wstatus;
    for (int i = 0; i < TASK_MAX; i++) if (tasks[i].state != T_FREE && tasks[i].ppid == t->pid) { tasks[i].ppid = 1; if (tasks[i].state == T_ZOMBIE) wakeup(&tasks[1 - 1 + 0]); }
    t->state = T_ZOMBIE;
    task_t *par = task_find(t->ppid); if (par) wakeup(par);
    schedule();
    for (;;) idle_poll();
}
void do_exit(int code) { finish((code & 0xFF) << 8); }
void do_exit_sig(int sig) { finish(sig & 0x7F); }
long do_wait4(int pid, int *ust, int options) {
    task_t *me = cur;
    for (;;) {
        bool any = false;
        for (int i = 0; i < TASK_MAX; i++) {
            task_t *c = &tasks[i];
            if (c->state == T_FREE || c->ppid != me->pid) continue;
            if (pid > 0 && c->pid != pid) continue;
            any = true;
            if (c->state == T_ZOMBIE) {
                int cp = c->pid, st = c->wstatus; c->state = T_FREE;
                if (ust && vm_copy_to_user(&me->space, (u64)(uptr)ust, &st, sizeof st)) return -14;
                return cp;
            }
        }
        if (!any) return -10;                                          // ECHILD
        if (options & 1) return 0;                                     // WNOHANG
        sleep_on(me); if (me->killed) return -4;
    }
}
int task_kill(int pid, int sig) {
    task_t *t = task_find(pid);
    if (!t || t->state == T_ZOMBIE) return -3;
    if (sig == 0 || sig == 17 || sig == 28 || sig == 23) return 0;     // existence check, SIGCHLD, SIGWINCH, SIGURG: nothing to do without handlers
    if (t->pid == 1) return 0;
    t->killed = true; t->kill_sig = sig;
    if (t->state == T_SLEEP) { t->state = T_RUN; t->wake_ms = 0; }
    return 0;
}

// ---------------- execve ----------------
static int abspath_exec(const char *path, char *out, size_t cap) {
    if (path[0] == '/') { k_strcpy(out, path); return 0; }
    size_t l = k_strlen(cur->cwd); if (l + k_strlen(path) + 2 > cap) return -36;
    k_strcpy(out, cur->cwd); if (l > 1) { out[l++] = '/'; } k_strcpy(out + l, path); return 0;
}
static long exec_into(task_t *t, trap_frame_t *tf, const char *path, const char *const *argv, const char *const *envp) {
    char ap[256]; if (abspath_exec(path, ap, sizeof ap)) return -36;
    vfs_node_t *n = vfs_resolve(vfs_root(), ap);
    if (!n) return -2;
    if (n->type != VFS_FILE) return -13;
    u64 sz = vfs_size(n);
    if (sz < 4 || sz > sizeof exec_buf) return -8;
    if (vfs_read(n, 0, exec_buf, (u32)sz) != (int)sz) return -5;
    const char *av2[66]; char interp[128], iarg[64], scr[256];
    if (exec_buf[0] == '#' && exec_buf[1] == '!') {                    // script: run its interpreter with the script as argument
        u32 i = 2, o = 0; while (i < sz && exec_buf[i] == ' ') i++;
        while (i < sz && exec_buf[i] != ' ' && exec_buf[i] != '\n' && o < sizeof interp - 1) interp[o++] = (char)exec_buf[i++];
        interp[o] = 0; o = 0; while (i < sz && exec_buf[i] == ' ') i++;
        while (i < sz && exec_buf[i] != '\n' && o < sizeof iarg - 1) iarg[o++] = (char)exec_buf[i++];
        iarg[o] = 0; k_strcpy(scr, ap);
        int k = 0; av2[k++] = interp; if (iarg[0]) av2[k++] = iarg; av2[k++] = scr;
        for (int j = 1; argv[j] && k < 64; j++) av2[k++] = argv[j];
        av2[k] = 0;
        vfs_node_t *in = vfs_resolve(vfs_root(), interp); if (!in || in->type != VFS_FILE) return -2;
        u64 isz = vfs_size(in); if (isz < 4 || isz > sizeof exec_buf || vfs_read(in, 0, exec_buf, (u32)isz) != (int)isz) return -8;
        sz = isz; argv = av2;
    }
    static uproc_t ld;
    k_memset(&ld, 0, sizeof ld);
    int r = uexec_load(&ld, exec_buf, (u32)sz, argv, envp, t->uid, t->gid, (u64)net_time_ms() * 2654435761u + (u64)t->pid);
    if (r < 0) { dbg_puts("[exec] "); dbg_puts(path); dbg_puts(": "); dbg_puts(uexec_strerror(r)); dbg_puts("\n"); }
    if (r < 0) return r == UE_MEM ? -12 : (r == UE_RANGE ? -1000 : r == UE_ARCH ? -1001 : r == UE_BAD ? -1002 : r == UE_DYNAMIC ? -1003 : -8);
    vm_space_t old = t->space; t->space = ld.space;
    if (old.pml4) vm_space_free(&old);
    t->brk_start = ld.brk_start; t->brk = ld.brk; t->mmap_next = ld.mmap_next; t->fs_base = ld.fs_base;
    const char *leaf = ap; for (const char *p = ap; *p; p++) if (*p == '/' && p[1]) leaf = p + 1;
    { int i = 0; for (; leaf[i] && i < 15; i++) t->name[i] = leaf[i]; t->name[i] = 0; }
    k_memset(tf, 0, 15 * 8);                                            // all general registers start at 0
    tf->rip = ld.entry; tf->rsp = ld.sp; tf->rflags = 2; tf->cs = 0x2b; tf->ss = 0x23; tf->vector = 0; tf->error = 0;
    return 0;
}
long do_execve(const char *path, const char *const *argv, const char *const *envp) {
    task_t *t = cur;
    long r = exec_into(t, t->tf, path, argv, envp);
    if (r == 0) arch_unix_set_current(t->space.pml4, t->ktop, t->fs_base);
    return r;
}

// ---------------- boot into PID 1 ----------------
bool unix_boot_wanted(void) {
    if (k_strstr(g_mb2.cmdline, "vesper.install") || k_strstr(g_mb2.cmdline, "vesper.legacy")) return false;
    if (initrd_present()) { int n = initrd_unpack(); (void)n; }
    // Ring 3 init is used on the live ISO (the base system rides along as a boot module) and when asked for with vesper.ring3. An installed
    // system boots the kernel's own login by default: the Ring 3 shell has no password check and no setuid yet, so it is opt-in until it has.
    bool live = initrd_present(), asked = k_strstr(g_mb2.cmdline, "vesper.ring3") != NULL;
    vfs_node_t *i = vfs_resolve(vfs_root(), "/sbin/init");
    return (live || asked) && i && i->type == VFS_FILE;
}
void unix_start(void) {
    arch_user_init();
    arch_unix_init();
    tty_init();
    task_t *t = task_alloc();
    k_strcpy(t->cwd, "/"); t->vt = 0;
    for (int i = 0; i < 3; i++) { ofile_t *f = of_new(OF_TTY); f->vt = 0; t->fd[i] = f; }
    static const char *const av[] = { "init", 0 };
    static const char *const ev[] = { "PATH=/bin:/sbin:/usr/bin:/usr/sbin", "TERM=vesper", "HOME=/root", 0 };
    trap_frame_t tf; k_memset(&tf, 0, sizeof tf);
    long r = exec_into(t, &tf, "/sbin/init", av, ev);
    if (r) {                                                            // cannot start: say so on the console and let the caller fall back to the built-in shell
        ps2kbd_set_unix_keys(false, 0); hid_set_cursor_keys(false); t->state = T_FREE; vga_clear();
        { char m[200]; const char *why = r == -1000 ? "linked below the user base: rebuild with gmake (user programs are pinned to 0x400000)" : r == -1001 ? "not a 64-bit x86_64 executable" : r == -1002 ? "damaged ELF headers" : r == -1003 ? "needs a dynamic linker" : r == -2 ? "no such file" : r == -12 ? "out of memory" : "unknown";
          k_snprintf(m, sizeof m, "unix: /sbin/init failed to load (error %d: %s); using the built-in shell\n", (int)r, why); vga_puts(m); }
        return;
    }
    t->ksp = arch_unix_prepare_stack(t->ktop, &tf);
    t->state = T_RUN;
    static u64 boot_ksp;
    cur = t;
    arch_unix_set_current(t->space.pml4, t->ktop, t->fs_base);
    unix_switch_to(&boot_ksp, t->ksp);
    for (;;) ;
}
#endif
