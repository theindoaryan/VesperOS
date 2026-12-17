// SPDX-License-Identifier: BSD-3-Clause
// The Linux x86_64 syscall ABI for the Unix process model: what native userland (lib/libc) and static musl executables call.
// Arguments: rdi rsi rdx r10 r8 r9, number in rax, result (or -errno) in rax.
#ifdef __x86_64__
#include "task.h"
#include "users.h"
#include "../net/dns.h"
#include "../net/tcpnet.h"
#include "power.h"
#include "modules.h"
#include "tty.h"
#include "uexec.h"
#include "string.h"
#include "athenalibc.h"
#include "agni_init.h"
#include "services.h"
#include "mfsfs.h"
#include "pmm.h"
#include "vga.h"
#include "twsh.h"

extern u32 net_time_ms(void);
extern void arch_unix_set_current(u64 ucr3, u64 ktop, u64 fs_base);
extern void tty_poll(void);

#define EPERM_ 1
#define ENOENT_ 2
#define EBADF_ 9
#define ENOMEM_ 12
#define EFAULT_ 14
#define EEXIST_ 17
#define ENOTDIR_ 20
#define EISDIR_ 21
#define EINVAL_ 22
#define EMFILE_ 24
#define ENOTTY_ 25
#define ESPIPE_ 29
#define ENOSYS_ 38

static long copy_out(task_t *t, u64 va, const void *p, u64 n) { return vm_copy_to_user(&t->space, va, p, n) ? -EFAULT_ : 0; }
static long copy_in(task_t *t, void *p, u64 va, u64 n) { return vm_copy_from_user(&t->space, p, va, n) ? -EFAULT_ : 0; }
static long ustr(task_t *t, u64 va, char *dst, size_t cap) {          // a NUL-terminated user string into dst: its length, or -errno
    size_t n = 0;
    for (;;) {
        u64 chunk = 4096 - (va & 4095); if (chunk > cap - 1 - n) chunk = cap - 1 - n;
        if (!chunk) return -36;
        if (vm_copy_from_user(&t->space, dst + n, va, chunk)) return -EFAULT_;
        for (u64 i = 0; i < chunk; i++) if (!dst[n + i]) return (long)(n + i);
        n += chunk; va += chunk;
    }
}
static ofile_t *fdget(task_t *t, long fd) { return (fd >= 0 && fd < FD_MAX) ? t->fd[fd] : 0; }

// absolute, normalised path ("." and ".." resolved)
static long abspath(task_t *t, const char *p, char *out, size_t cap) {
    char tmp[300];
    if (p[0] == '/') { if (k_strlen(p) >= sizeof tmp) return -36; k_strcpy(tmp, p); }
    else { if (k_strlen(t->cwd) + k_strlen(p) + 2 >= sizeof tmp) return -36; k_strcpy(tmp, t->cwd); size_t l = k_strlen(tmp); if (l > 1) tmp[l++] = '/'; k_strcpy(tmp + l, p); }
    size_t o = 0; out[o++] = '/'; out[o] = 0;
    for (char *c = tmp; *c;) {
        while (*c == '/') c++;
        char *e = c; while (*e && *e != '/') e++;
        size_t n = (size_t)(e - c);
        if (n == 0) break;
        if (n == 1 && c[0] == '.') { }
        else if (n == 2 && c[0] == '.' && c[1] == '.') { if (o > 1) { o--; while (o > 1 && out[o - 1] != '/') o--; if (o > 1) o--; out[o] = 0; if (o == 0) { out[o++] = '/'; out[o] = 0; } } }
        else { if (o + n + 2 > cap) return -36; if (o > 1) out[o++] = '/'; k_memcpy(out + o, c, n); o += n; out[o] = 0; }
        c = e;
    }
    if (o == 0) { out[0] = '/'; out[1] = 0; }
    return 0;
}
static void split(char *ap, char **dir, char **name) {                // "/a/b" -> dir "/a", name "b" (destroys ap)
    char *sl = ap; for (char *p = ap; *p; p++) if (*p == '/') sl = p;
    *name = sl + 1;
    if (sl == ap) { *dir = "/"; } else { *sl = 0; *dir = ap; }
}

static void fill_stat(u8 *b, vfs_node_t *n, int kind) {
    k_memset(b, 0, 144);
    u32 mode = 0644, uid = 0, gid = 0, nl = 1; u64 size = 0, mt = 0;
    if (n) { if (vfs_stat(n, &mode, &uid, &gid, &nl, &size, &mt)) { mode = n->type == VFS_DIR ? 0755 : 0644; uid = gid = 0; nl = 1; mt = 0; size = vfs_size(n); } mode &= 07777; mode |= n->type == VFS_DIR ? 0040000 : 0100000; }
    else if (kind == OF_PIPE_R || kind == OF_PIPE_W) mode = 0010600; else mode = 0020620;
    *(u64 *)(b + 8) = n ? (u64)(n->mfs_ino ? n->mfs_ino : 1) : 1;
    *(u64 *)(b + 16) = nl; *(u32 *)(b + 24) = mode; *(u32 *)(b + 28) = uid; *(u32 *)(b + 32) = gid;
    *(u64 *)(b + 48) = size; *(u64 *)(b + 56) = 4096; *(u64 *)(b + 64) = (size + 511) / 512; *(u64 *)(b + 88) = mt;
}

static ofile_t *open_dev(task_t *t, const char *name, int flags) {
    ofile_t *f;
    if (!k_strcmp(name, "null")) return of_new(OF_NULL);
    int vt = -1;
    if (!k_strcmp(name, "tty")) vt = t->vt; else if (!k_strcmp(name, "console")) vt = tty_active();
    else if (!k_strncmp(name, "tty", 3) && name[3] >= '1' && name[3] <= '0' + NVT && !name[4]) vt = name[3] - '1';
    if (vt < 0) return 0;
    (void)flags; f = of_new(OF_TTY); if (f) f->vt = vt; return f;
}

static long sys_open(task_t *t, u64 upath, int flags, int mode) {
    char p[256], ap[256]; long r = ustr(t, upath, p, sizeof p); if (r < 0) return r;
    if ((r = abspath(t, p, ap, sizeof ap))) return r;
    ofile_t *f = 0;
    if (!k_strncmp(ap, "/dev/", 5)) { f = open_dev(t, ap + 5, flags); if (!f) return -ENOENT_; }
    else {
        vfs_node_t *n = vfs_resolve(vfs_root(), ap);
        if (!n) {
            if (!(flags & 0100)) return -ENOENT_;
            char *dir, *name; split(ap, &dir, &name);
            vfs_node_t *d = vfs_resolve(vfs_root(), dir); if (!d || d->type != VFS_DIR) return -ENOENT_;
            if (!*name) return -EINVAL_;
            if (vfs_create(d, name, &n) || !n) return -28;
            if (n->on_mfs && vfs_mfs()) mfs_chmod(vfs_mfs(), n->mfs_ino, (u32)mode & 0777 & ~022u);
        } else if ((flags & 0100) && (flags & 0200)) return -EEXIST_;
        if (n->type == VFS_DIR) { if ((flags & 3) != 0) return -EISDIR_; f = of_new(OF_DIR); if (f) f->node = n; }
        else {
            if (n->type != VFS_FILE) return -13;
            if ((flags & 01000) && (flags & 3) != 0) { if (!n->on_mfs) return -30; vfs_truncate(n, 0); }
            if ((flags & 3) != 0 && !n->on_mfs) return -30;
            f = of_new(OF_FILE); if (f) { f->node = n; f->flags = flags; }
        }
    }
    if (!f) return -23;
    int fd = fd_install(t, f, 0); if (fd < 0) { of_unref(f); return fd; }
    return fd;
}

static long sys_getdents(task_t *t, int fd, u64 ubuf, u32 cnt) {
    ofile_t *f = fdget(t, fd); if (!f) return -EBADF_; if (f->kind != OF_DIR) return -ENOTDIR_;
    u8 kb[512]; u32 used = 0; long total = 0;
    while (used + 280 <= cnt && total + 280 <= (long)sizeof kb + 4096) {
        char name[256]; u8 type = 8; u64 ino;
        if (f->off == 0) { k_strcpy(name, "."); type = 4; ino = 1; }
        else if (f->off == 1) { k_strcpy(name, ".."); type = 4; ino = 1; }
        else { vfs_type_t vt; if (!vfs_readdir(f->node, &f->cookie, name, sizeof name, &vt)) break; type = vt == VFS_DIR ? 4 : 8; ino = 2 + f->cookie; }
        u32 nl = (u32)k_strlen(name), reclen = (19 + nl + 1 + 7) & ~7u;
        if (used + reclen > cnt) { if (f->off >= 2) f->cookie--; break; }   // does not fit: leave it for the next call
        k_memset(kb, 0, reclen);
        *(u64 *)kb = ino; *(u64 *)(kb + 8) = f->off + 1; *(u16 *)(kb + 16) = (u16)reclen; kb[18] = type; k_memcpy(kb + 19, name, nl + 1);
        if (copy_out(t, ubuf + used, kb, reclen)) return -EFAULT_;
        used += reclen; f->off++; total = used;
    }
    return used;
}

static long sys_rw(task_t *t, int fd, u64 ubuf, u64 len, bool wr) {
    ofile_t *f = fdget(t, fd); if (!f) return -EBADF_;
    u8 kb[1024]; u64 done = 0;
    while (done < len) {
        u32 n = (u32)(len - done > sizeof kb ? sizeof kb : len - done);
        long r;
        if (wr) { if (copy_in(t, kb, ubuf + done, n)) return done ? (long)done : -EFAULT_; r = of_write(f, kb, n); }
        else { r = of_read(f, kb, n); if (r > 0 && copy_out(t, ubuf + done, kb, (u64)r)) return done ? (long)done : -EFAULT_; }
        if (r < 0) return done ? (long)done : r;
        done += (u64)r;
        if (!wr && (u64)r < n) break;                                     // a short read: that is all there is for now
        if (r == 0) break;
    }
    return (long)done;
}
static long sys_iov(task_t *t, int fd, u64 uiov, int cnt, bool wr) {
    long total = 0;
    for (int i = 0; i < cnt && i < 64; i++) {
        u64 v[2]; if (copy_in(t, v, uiov + (u64)i * 16, 16)) return -EFAULT_;
        long r = sys_rw(t, fd, v[0], v[1], wr);
        if (r < 0) return total ? total : r;
        total += r; if ((u64)r < v[1]) break;
    }
    return total;
}

static long sys_brk(task_t *t, u64 addr) {
    if (!addr || addr < t->brk_start) return (long)t->brk;
    if (addr > t->brk_start + UE_BRK_MAX) return (long)t->brk;
    u64 ot = (t->brk + 4095) & ~4095ull, nt = (addr + 4095) & ~4095ull;
    if (nt > ot) { if (vm_map_anon(&t->space, ot, nt - ot, VM_W)) return (long)t->brk; }
    else if (nt < ot) vm_unmap(&t->space, nt, ot - nt);
    t->brk = addr; return (long)addr;
}
static long sys_mmap(task_t *t, u64 addr, u64 len, u64 flags, long fd) {
    if (!len) return -EINVAL_;
    if (!(flags & 0x20) || fd != -1) return -19;                          // only anonymous memory: no file mappings yet
    u64 pages = (len + 4095) >> 12; if (pages > (UE_MMAP_MAX >> 12)) return -ENOMEM_;
    u64 va;
    if (flags & 0x10) { if (addr & 4095 || addr < VM_USER_BASE) return -EINVAL_; va = addr; vm_unmap(&t->space, va, pages << 12); }
    else { va = t->mmap_next; t->mmap_next += pages << 12; if (t->mmap_next > UE_MMAP_BASE + (4ull << 30)) return -ENOMEM_; }
    if (vm_map_anon(&t->space, va, pages << 12, VM_W)) return -ENOMEM_;
    return (long)va;
}

static long sys_execve(task_t *t, u64 upath, u64 uargv, u64 uenv) {
    char path[256]; static char strs[8192]; const char *av[66], *ev[66]; int na = 0, ne = 0; u32 so = 0;
    long r = ustr(t, upath, path, sizeof path); if (r < 0) return r;
    for (int pass = 0; pass < 2; pass++) {
        u64 base = pass ? uenv : uargv; if (!base) continue;
        for (int i = 0; i < 64; i++) {
            u64 sp; if (copy_in(t, &sp, base + (u64)i * 8, 8)) return -EFAULT_;
            if (!sp) break;
            char tmp[1024]; long l = ustr(t, sp, tmp, sizeof tmp); if (l < 0) return l;
            if (so + (u32)l + 1 > sizeof strs) return -7;
            k_memcpy(strs + so, tmp, (size_t)l + 1);
            if (pass) ev[ne++] = strs + so; else av[na++] = strs + so;
            so += (u32)l + 1;
        }
    }
    av[na] = 0; ev[ne] = 0;
    return do_execve(path, av, ev);
}

static void u_uname(task_t *t, u64 ub) {
    char u[390]; k_memset(u, 0, sizeof u);
    k_strcpy(u, "VesperOS"); k_strcpy(u + 65, agni_hostname()); k_strcpy(u + 130, "0.1"); k_strcpy(u + 195, "VesperOS 1 Aether"); k_strcpy(u + 260, "x86_64");
    copy_out(t, ub, u, sizeof u);
}

static long agni_call(task_t *t, long op, u64 a, u64 b, u64 c) {
    char name[64];
    switch (op) {
    case 1: case 2: case 3: {
        if (ustr(t, a, name, sizeof name) < 0) return -EFAULT_;
        if (service_status(name) < 0) {                                       // not a service: rc.conf also names drivers (usb-uhci, xhci); those are modules
            char mn[48]; size_t i = 0; for (; name[i] && i < sizeof mn - 1; i++) mn[i] = name[i] == '-' ? '_' : name[i]; mn[i] = 0;
            if (module_exists(mn)) return op == 1 ? (module_enable(mn) >= 0 ? 0 : -1) : op == 2 ? (module_disable(mn) >= 0 ? 0 : -1) : (module_loaded(mn) ? 1 : 0);
        }
        return op == 1 ? service_start(name) : op == 2 ? service_stop(name) : service_status(name); }
    case 4: return 0;                                                     // hostname is read from /etc/agni/rc.conf by the kernel itself
    case 10: {                                                            // AGNI_AUTH: user name + password -> account record (login(1)); the caller must be root
        if (t->uid != 0) return -EPERM_;
        char pw[96]; if (ustr(t, a, name, sizeof name) < 0 || ustr(t, b, pw, sizeof pw) < 0) return -EFAULT_;
        users_load();                                                    // pick up password changes made since boot
        acct_db_t *db = users_db(); int ui = acct_find_user(db, name);
        bool ok = ui >= 0 && acct_check_password(db, name, pw);
        for (u32 i = 0; i < sizeof pw; i++) pw[i] = 0;
        if (!ok) { u32 t0 = net_time_ms(); while (net_time_ms() - t0 < 1500) { } return -13; }          // a failed attempt costs 1.5 s
        struct { u32 uid, gid; char home[40], shell[24]; } rec; k_memset(&rec, 0, sizeof rec);
        rec.uid = db->users[ui].uid; rec.gid = db->users[ui].gid; k_strcpy(rec.home, db->users[ui].home); k_strcpy(rec.shell, db->users[ui].shell);
        return copy_out(t, c, &rec, sizeof rec) ? -EFAULT_ : 0; }
    case 9: {                                                             // AGNI_RESOLVE: name -> IPv4 address (host byte order, first octet in the top byte)
        if (ustr(t, a, name, sizeof name) < 0) return -EFAULT_;
        u32 ip = 0; int r = dns_resolve(name, &ip);
        if (r < 0) return -2;                                             // ENOENT: no such host, or no DNS server configured
        u32 out = ip; return copy_out(t, b, &out, 4) ? -EFAULT_ : 0; }
    case 7: return 0;
    case 5: case 6: case 8:                                               // reboot, halt, poweroff: only root, and only after the volume is synced
        if (t->uid != 0) return -EPERM_;
        if (op == 5) power_reboot(); else if (op == 6) power_halt(); else power_off();
    }
    (void)b; return -EINVAL_;
}

static long syscall_dispatch(task_t *t, trap_frame_t *f) {
    u64 n = f->rax, a1 = f->rdi, a2 = f->rsi, a3 = f->rdx, a4 = f->r10, a5 = f->r8;
    char p[256], ap[256]; long r;
    switch (n) {
    case 0:  return sys_rw(t, (int)a1, a2, a3, false);
    case 1:  return sys_rw(t, (int)a1, a2, a3, true);
    case 2:  return sys_open(t, a1, (int)a2, (int)a3);
    case 257: return sys_open(t, a2, (int)a3, (int)a4);                   // openat: the directory descriptor is ignored (paths are absolute or cwd-relative)
    case 3:  { ofile_t *o = fdget(t, (long)a1); if (!o) return -EBADF_; t->fd[a1] = 0; of_unref(o); return 0; }
    case 4: case 6: case 262: {
        u64 up = n == 262 ? a2 : a1, us = n == 262 ? a3 : a2;
        if ((r = ustr(t, up, p, sizeof p)) < 0) return r; if ((r = abspath(t, p, ap, sizeof ap))) return r;
        u8 st[144];
        if (!k_strncmp(ap, "/dev", 4) && (!ap[4] || ap[4] == '/')) { ofile_t *d = ap[4] ? open_dev(t, ap + 5, 0) : 0; if (ap[4] && !d) return -ENOENT_; fill_stat(st, 0, d ? d->kind : OF_TTY); if (!ap[4]) { *(u32 *)(st + 24) = 0040755; } if (d) of_unref(d); }
        else { vfs_node_t *nd = vfs_resolve(vfs_root(), ap); if (!nd) return -ENOENT_; fill_stat(st, nd, 0); }
        return copy_out(t, us, st, 144); }
    case 5:  { ofile_t *o = fdget(t, (long)a1); if (!o) return -EBADF_; u8 st[144]; fill_stat(st, (o->kind == OF_FILE || o->kind == OF_DIR) ? o->node : 0, o->kind); return copy_out(t, a2, st, 144); }
    case 8:  { ofile_t *o = fdget(t, (long)a1); if (!o) return -EBADF_; if (o->kind != OF_FILE) return -ESPIPE_;
               long off = (long)a2; u64 base = a3 == 0 ? 0 : a3 == 1 ? o->off : vfs_size(o->node); if (a3 > 2) return -EINVAL_;
               if ((long)base + off < 0) return -EINVAL_; o->off = base + (u64)off; return (long)o->off; }
    case 9:  return sys_mmap(t, a1, a2, a4, (long)a5);
    case 10: case 28: return 0;                                           // mprotect, madvise: pages are always read/write/execute for now
    case 11: return vm_unmap(&t->space, a1, (a2 + 4095) & ~4095ull) ? -EINVAL_ : 0;
    case 12: return sys_brk(t, a1);
    case 13: case 14: case 131: return 0;                                 // rt_sigaction, rt_sigprocmask, sigaltstack: accepted, no handlers are run
    case 16: { ofile_t *o = fdget(t, (long)a1); if (!o) return -EBADF_; if (o->kind != OF_TTY) return -ENOTTY_; return tty_ioctl(o->vt, a2, a3, &t->space); }
    case 19: return sys_iov(t, (int)a1, a2, (int)a3, false);
    case 20: return sys_iov(t, (int)a1, a2, (int)a3, true);
    case 21: if ((r = ustr(t, a1, p, sizeof p)) < 0) return r; if ((r = abspath(t, p, ap, sizeof ap))) return r; return (vfs_resolve(vfs_root(), ap) || !k_strncmp(ap, "/dev", 4)) ? 0 : -ENOENT_;
    case 41: {                                                            // socket(AF_INET, SOCK_STREAM, 0): TCP over IPv4 only
        if (a1 != 2 || (a2 & 0xf) != 1) return -97;                       // EAFNOSUPPORT
        ofile_t *f = of_new(OF_SOCK); if (!f) return -23; f->sock = -1;
        int fd = fd_install(t, f, 0); if (fd < 0) { of_unref(f); return fd; } return fd; }
    case 42: {                                                            // connect(fd, struct sockaddr_in *, len): blocks until established or failed
        ofile_t *f = fdget(t, (long)a1); if (!f || f->kind != OF_SOCK) return -EBADF_;
        u8 sa[16]; if (a3 < 8 || copy_in(t, sa, a2, 8)) return -EFAULT_;
        if (sa[0] != 2 || sa[1] != 0) return -97;
        u16 port = (u16)(((u16)sa[2] << 8) | sa[3]); u32 ip = ((u32)sa[4] << 24) | ((u32)sa[5] << 16) | ((u32)sa[6] << 8) | sa[7];
        if (f->sock >= 0) return -106;                                    // EISCONN
        int h = tcp_connect_wait(tcpnet(), ip, port, 15000);
        if (h < 0) return h == TCP_E_TIMEDOUT ? -110 : -111;              // ETIMEDOUT / ECONNREFUSED
        f->sock = h; return 0; }
    case 44: { ofile_t *f = fdget(t, (long)a1); if (!f || f->kind != OF_SOCK) return -EBADF_; return sys_rw(t, (int)a1, a2, a3, true); }     // sendto without an address = write
    case 45: { ofile_t *f = fdget(t, (long)a1); if (!f || f->kind != OF_SOCK) return -EBADF_; return sys_rw(t, (int)a1, a2, a3, false); }    // recvfrom without an address = read
    case 48: { ofile_t *f = fdget(t, (long)a1); if (!f || f->kind != OF_SOCK) return -EBADF_; return 0; }                                       // shutdown: close does the work
    case 54: case 55: { ofile_t *f = fdget(t, (long)a1); if (!f || f->kind != OF_SOCK) return -EBADF_; return 0; }                              // set/getsockopt: accepted, nothing to set
    case 22: case 293: { ofile_t *rd, *wr; if ((r = pipe_create(&rd, &wr))) return r; int fds[2]; fds[0] = fd_install(t, rd, 0); fds[1] = fd_install(t, wr, 0);
               if (fds[0] < 0 || fds[1] < 0) { if (fds[0] >= 0) t->fd[fds[0]] = 0; if (fds[1] >= 0) t->fd[fds[1]] = 0; of_unref(rd); of_unref(wr); return -EMFILE_; }
               return copy_out(t, a1, fds, 8); }
    case 32: { ofile_t *o = fdget(t, (long)a1); if (!o) return -EBADF_; int fd = fd_install(t, o, 0); if (fd >= 0) of_ref(o); return fd; }
    case 33: { ofile_t *o = fdget(t, (long)a1); if (!o) return -EBADF_; if (a2 >= FD_MAX) return -EBADF_; if (a1 == a2) return (long)a2;
               if (t->fd[a2]) of_unref(t->fd[a2]); t->fd[a2] = o; of_ref(o); return (long)a2; }
    case 72: { ofile_t *o = fdget(t, (long)a1); if (!o) return -EBADF_;
               if (a2 == 0) { int fd = fd_install(t, o, (int)a3); if (fd >= 0) of_ref(o); return fd; }
               if (a2 == 3) return o->flags; return 0; }
    case 35: { u64 ts[2]; if (copy_in(t, ts, a1, 16)) return -EFAULT_; u64 ms = ts[0] * 1000 + ts[1] / 1000000; if (!ms && (ts[0] || ts[1])) ms = 1;
               if (ms) { t->wake_ms = net_time_ms() + (u32)ms; t->state = T_SLEEP; t->chan = 0; schedule(); t->wake_ms = 0; } return t->killed ? -4 : 0; }
    case 39: case 186: case 218: return t->pid;
    case 110: return t->ppid;
    case 111: case 121: case 112: case 109: return t->pid;
    case 105: if (t->uid == 0 || (u32)a1 == t->uid) { t->uid = (u32)a1; return 0; } return -EPERM_;       // setuid: root may become anyone, others only themselves
    case 106: if (t->uid == 0 || (u32)a1 == t->gid) { t->gid = (u32)a1; return 0; } return -EPERM_;
    case 102: case 107: return t->uid;
    case 104: case 108: return t->gid;
    case 56: case 57: case 58: return do_fork();
    case 59: return sys_execve(t, a1, a2, a3);
    case 60: case 231: do_exit((int)a1);
    case 61: return do_wait4((int)a1, (int *)(uptr)a2, (int)a3);
    case 62: return task_kill((int)a1, (int)a2);
    case 234: return task_kill((int)a2, (int)a3);
    case 63: u_uname(t, a1); return 0;
    case 79: { u32 l = (u32)k_strlen(t->cwd) + 1; if (l > a2) return -34; return copy_out(t, a1, t->cwd, l) ? -EFAULT_ : (long)l; }
    case 80: if ((r = ustr(t, a1, p, sizeof p)) < 0) return r; if ((r = abspath(t, p, ap, sizeof ap))) return r;
             { vfs_node_t *d = vfs_resolve(vfs_root(), ap); if (!d) return -ENOENT_; if (d->type != VFS_DIR) return -ENOTDIR_; k_strcpy(t->cwd, ap); return 0; }
    case 82: { char p2[256], ap2[256]; if ((r = ustr(t, a1, p, sizeof p)) < 0) return r; if ((r = ustr(t, a2, p2, sizeof p2)) < 0) return r;
               if ((r = abspath(t, p, ap, sizeof ap)) || (r = abspath(t, p2, ap2, sizeof ap2))) return r;
               char *od, *on, *nd, *nn; split(ap, &od, &on); split(ap2, &nd, &nn);
               vfs_node_t *d1 = vfs_resolve(vfs_root(), od), *d2 = vfs_resolve(vfs_root(), nd);
               if (!d1 || !d2 || !vfs_find_child(d1, on)) return -ENOENT_; return vfs_rename(d1, on, d2, nn) ? -EPERM_ : 0; }
    case 83: { if ((r = ustr(t, a1, p, sizeof p)) < 0) return r; if ((r = abspath(t, p, ap, sizeof ap))) return r; char *dir, *name; split(ap, &dir, &name);
               vfs_node_t *d = vfs_resolve(vfs_root(), dir); if (!d || d->type != VFS_DIR) return -ENOENT_; if (vfs_find_child(d, name)) return -EEXIST_;
               vfs_node_t *nn = 0; if (vfs_mkdir_on_mfs(d, name, &nn) || !nn) return -28; if (nn->on_mfs && vfs_mfs()) mfs_chmod(vfs_mfs(), nn->mfs_ino, (u32)a2 & 0777 & ~022u); return 0; }
    case 84: case 87: { if ((r = ustr(t, a1, p, sizeof p)) < 0) return r; if ((r = abspath(t, p, ap, sizeof ap))) return r; char *dir, *name; split(ap, &dir, &name);
               vfs_node_t *d = vfs_resolve(vfs_root(), dir); if (!d || !vfs_find_child(d, name)) return -ENOENT_; return vfs_remove(d, name) ? -EPERM_ : 0; }
    case 95: return 022;
    case 96: { u64 tv[2] = { 1700000000ull + net_time_ms() / 1000, (net_time_ms() % 1000) * 1000ull }; return a1 ? copy_out(t, a1, tv, 16) : 0; }
    case 97: case 302: { u64 rl[2] = { ~0ull, ~0ull }; u64 dst = n == 97 ? a2 : a4; return dst ? copy_out(t, dst, rl, 16) : 0; }
    case 99: { u8 si[112]; k_memset(si, 0, sizeof si); *(long *)si = net_time_ms() / 1000; *(u64 *)(si + 32) = pmm_total_frames() * 4096; *(u64 *)(si + 40) = pmm_free_frames() * 4096; *(u32 *)(si + 104) = 1; return copy_out(t, a1, si, sizeof si); }
    case 158: if (a1 == 0x1002) { t->fs_base = a2; arch_unix_set_current(t->space.pml4, t->ktop, t->fs_base); return 0; } if (a1 == 0x1003) return copy_out(t, a2, &t->fs_base, 8); return -EINVAL_;
    case 201: { u64 s = 1700000000ull + net_time_ms() / 1000; if (a1) copy_out(t, a1, &s, 8); return (long)s; }
    case 228: { u32 ms = net_time_ms(); u64 ts[2]; ts[0] = (a1 == 0 ? 1700000000ull : 0) + ms / 1000; ts[1] = (ms % 1000) * 1000000ull; return copy_out(t, a2, ts, 16); }
    case 217: return sys_getdents(t, (int)a1, a2, (u32)a3);
    case 78: return -ENOSYS_;
    case 318: { u8 rb[64]; static u64 rs = 88172645463325252ull; u64 k = a2 > 64 ? 64 : a2; for (u64 i = 0; i < k; i++) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; rb[i] = (u8)(rs ^ net_time_ms()); } return copy_out(t, a1, rb, k) ? -EFAULT_ : (long)k; }
    case 0x1000: return agni_call(t, (long)a1, a2, a3, a4);
    }
    return -ENOSYS_;
}

static void user_fault(task_t *t, trap_frame_t *f) {
    u64 cr2 = 0; __asm__ volatile ("movq %%cr2, %0" : "=r"(cr2));
    char m[160]; k_snprintf(m, sizeof m, "\r\n[%d] %s: %s at rip=%x address=%x\r\n", t->pid, t->name, f->vector == 14 ? "segmentation fault" : f->vector == 6 ? "illegal instruction" : f->vector == 13 ? "general protection fault" : "fatal exception", (u32)f->rip, (u32)cr2);
    tty_write(t->vt, (const u8 *)m, (u32)k_strlen(m));
    do_exit_sig(f->vector == 6 ? 4 : f->vector == 0 ? 8 : 11);
}

void unix_trap(trap_frame_t *f) {
    task_t *t = task_cur();
    t->tf = f;
    tty_poll();                                                           // keys are only noticed when the kernel runs: look at the keyboard on every entry
    if (f->vector == 0x80) f->rax = (u64)syscall_dispatch(t, f);
    else user_fault(t, f);
    if (t->killed && t->pid != 1) do_exit_sig(t->kill_sig);
}
#endif
