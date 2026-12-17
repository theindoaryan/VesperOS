// SPDX-License-Identifier: BSD-3-Clause
// 64-bit only: paging and 64-bit arithmetic, and the 32-bit kernel has no libgcc for the latter
#if defined(__x86_64__)
#include "syscall.h"
#include "vm.h"
#include "string.h"

enum { SYS_read = 0, SYS_write = 1, SYS_open = 2, SYS_close = 3, SYS_fstat = 5, SYS_lseek = 8, SYS_mmap = 9, SYS_mprotect = 10,
       SYS_munmap = 11, SYS_brk = 12, SYS_rt_sigaction = 13, SYS_rt_sigprocmask = 14, SYS_ioctl = 16, SYS_writev = 20, SYS_access = 21,
       SYS_sched_yield = 24, SYS_nanosleep = 35, SYS_getpid = 39, SYS_exit = 60, SYS_uname = 63, SYS_getcwd = 79, SYS_gettimeofday = 96,
       SYS_getuid = 102, SYS_getgid = 104, SYS_geteuid = 107, SYS_getegid = 108, SYS_arch_prctl = 158, SYS_gettid = 186,
       SYS_set_tid_address = 218, SYS_clock_gettime = 228, SYS_exit_group = 231, SYS_openat = 257, SYS_getrandom = 318 };

#define PAGE VM_PAGE
#define AT_FDCWD ((u64)-100)
#define MAP_FIXED 0x10
#define MAP_ANON  0x20

static u64 rnd(u64 *s) { u64 x = *s ? *s : 0x9E3779B97F4A7C15ull; x ^= x << 13; x ^= x >> 7; x ^= x << 17; return *s = x; }

static long console_out(uproc_t *p, const usys_host_t *h, u64 va, u64 len) {
    char buf[256]; u64 done = 0;
    while (done < len) {
        u64 n = len - done < sizeof buf ? len - done : sizeof buf;
        if (vm_copy_from_user(&p->space, buf, va + done, n)) return done ? (long)done : -EFAULT;
        h->console_write(buf, (int)n);
        done += n;
    }
    return (long)done;
}

static long sys_write(uproc_t *p, const usys_host_t *h, u64 fd, u64 buf, u64 len) {
    if (fd >= UP_FDS || p->fd[fd].kind != 1 || fd == 0) return -EBADF;      // stdout and stderr (and any console duplicate) only
    return console_out(p, h, buf, len);
}

static long sys_read(uproc_t *p, const usys_host_t *h, u64 fd, u64 buf, u64 len) {
    if (fd >= UP_FDS || !p->fd[fd].kind) return -EBADF;
    if (len > (1u << 20)) len = 1u << 20;
    char tmp[512]; u64 done = 0;
    if (p->fd[fd].kind == 1) {
        if (fd != 0) return -EBADF;
        u64 n = len < sizeof tmp ? len : sizeof tmp;
        int got = n ? h->console_read(tmp, (int)n) : 0;
        if (got <= 0) return got;
        return vm_copy_to_user(&p->space, buf, tmp, (u64)got) ? -EFAULT : got;
    }
    ufd_t *f = &p->fd[fd];
    while (done < len && f->off < f->size) {
        u64 n = len - done; if (n > sizeof tmp) n = sizeof tmp; if (n > f->size - f->off) n = f->size - f->off;
        int got = h->file_read(f->handle, f->off, tmp, (u32)n);
        if (got < 0) return done ? (long)done : got;
        if (got == 0) break;
        if (vm_copy_to_user(&p->space, buf + done, tmp, (u64)got)) return done ? (long)done : -EFAULT;
        done += (u64)got; f->off += (u64)got;
    }
    return (long)done;
}

static long sys_open(uproc_t *p, const usys_host_t *h, u64 path, u64 flags) {
    char name[256];
    int n = vm_strncpy_from_user(&p->space, name, path, sizeof name);
    if (n == -1) return -EFAULT;
    if (n < 0) return -EINVAL;
    if ((flags & 3) != 0) return -EACCES;                                    // read only for now
    int fd = 3; while (fd < UP_FDS && p->fd[fd].kind) fd++;
    if (fd == UP_FDS) return -EINVAL;
    u64 handle, size; int r = h->file_open(name, &handle, &size);
    if (r < 0) return r;
    p->fd[fd].kind = 2; p->fd[fd].handle = handle; p->fd[fd].off = 0; p->fd[fd].size = size;
    return fd;
}

static long sys_brk(uproc_t *p, u64 addr) {
    if (addr == 0 || addr < p->brk_start) return (long)p->brk;
    if (addr > p->brk_start + UE_BRK_MAX) return (long)p->brk;
    u64 newtop = (addr + PAGE - 1) & ~(PAGE - 1), oldtop = (p->brk + PAGE - 1) & ~(PAGE - 1);
    if (newtop > oldtop) { if (vm_map_anon(&p->space, oldtop, newtop - oldtop, VM_W | VM_X)) return (long)p->brk; p->total_pages += (newtop - oldtop) / PAGE; }
    else if (newtop < oldtop) { vm_unmap(&p->space, newtop, oldtop - newtop); p->total_pages -= (oldtop - newtop) / PAGE; }
    p->brk = addr;
    return (long)p->brk;
}

static long sys_mmap(uproc_t *p, u64 addr, u64 len, u64 flags, u64 fd) {
    if (!len || !(flags & MAP_ANON) || (long long)fd != -1) return -ENOSYS;        // file-backed mappings come with the page cache
    u64 pages = (len + PAGE - 1) / PAGE;
    if (pages * PAGE > UE_MMAP_MAX) return -ENOMEM;
    u64 va;
    if ((flags & MAP_FIXED) && addr && !(addr & (PAGE - 1))) { va = addr; if (va < VM_USER_BASE || va + pages * PAGE > VM_USER_TOP) return -EINVAL; vm_unmap(&p->space, va, pages * PAGE); }
    else { va = p->mmap_next; if (va + pages * PAGE > UE_MMAP_BASE + UE_MMAP_MAX * 16) return -ENOMEM; p->mmap_next += pages * PAGE; }
    if (vm_map_anon(&p->space, va, pages * PAGE, VM_W | VM_X)) return -ENOMEM;
    p->total_pages += pages;
    return (long)va;
}

static long sys_fstat(uproc_t *p, u64 fd, u64 buf) {
    if (fd >= UP_FDS || !p->fd[fd].kind) return -EBADF;
    u8 st[144]; k_memset(st, 0, sizeof st);
    u32 mode = p->fd[fd].kind == 1 ? 0020620u : 0100644u; u64 size = p->fd[fd].kind == 2 ? p->fd[fd].size : 0, blk = 4096;
    k_memcpy(st + 24, &mode, 4); k_memcpy(st + 48, &size, 8); k_memcpy(st + 56, &blk, 8);
    return vm_copy_to_user(&p->space, buf, st, sizeof st) ? -EFAULT : 0;
}

long usys_dispatch(uproc_t *p, const usys_host_t *h, u64 num, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, u64 a6) {
    (void)a6;
    switch (num) {
        case SYS_write:  return sys_write(p, h, a1, a2, a3);
        case SYS_read:   return sys_read(p, h, a1, a2, a3);
        case SYS_writev: {
            if (a1 >= UP_FDS || p->fd[a1].kind != 1 || a1 == 0) return -EBADF;
            if (a3 > 64) return -EINVAL;
            long total = 0;
            for (u64 i = 0; i < a3; i++) {
                u64 iov[2]; if (vm_copy_from_user(&p->space, iov, a2 + i * 16, 16)) return total ? total : -EFAULT;
                long r = console_out(p, h, iov[0], iov[1]); if (r < 0) return total ? total : r;
                total += r;
            }
            return total;
        }
        case SYS_open:   return sys_open(p, h, a1, a2);
        case SYS_openat: return a1 == AT_FDCWD ? sys_open(p, h, a2, a3) : -EBADF;
        case SYS_close:  if (a1 >= UP_FDS || !p->fd[a1].kind) return -EBADF; if (a1 >= 3) p->fd[a1].kind = 0; return 0;
        case SYS_lseek: {
            if (a1 >= UP_FDS || !p->fd[a1].kind) return -EBADF;
            if (p->fd[a1].kind != 2) return -ESPIPE;
            long long off = (long long)a2, base = a3 == 0 ? 0 : (a3 == 1 ? (long long)p->fd[a1].off : (long long)p->fd[a1].size);
            if (a3 > 2 || base + off < 0) return -EINVAL;
            p->fd[a1].off = (u64)(base + off); return (long)p->fd[a1].off;
        }
        case SYS_fstat:  return sys_fstat(p, a1, a2);
        case SYS_ioctl:  return -ENOTTY;                                      // not a terminal as far as the C library is concerned: output is fully buffered
        case SYS_access: return -ENOENT;
        case SYS_brk:    return sys_brk(p, a1);
        case SYS_mmap:   return sys_mmap(p, a1, a2, a4, a5);
        case SYS_munmap: if (a1 & (PAGE - 1)) return -EINVAL; vm_unmap(&p->space, a1, a2); return 0;
        case SYS_mprotect: case SYS_rt_sigaction: case SYS_rt_sigprocmask: case SYS_sched_yield: return 0;
        case SYS_nanosleep: return 0;
        case SYS_getpid: case SYS_gettid: return p->pid;
        case SYS_set_tid_address: return p->pid;
        case SYS_getuid: case SYS_geteuid: return (long)p->uid;
        case SYS_getgid: case SYS_getegid: return (long)p->gid;
        case SYS_getcwd: { if (a2 < 2) return -ERANGE; return vm_copy_to_user(&p->space, a1, "/", 2) ? -EFAULT : 2; }
        case SYS_uname: {
            char u[6][65]; k_memset(u, 0, sizeof u);
            k_strcpy(u[0], "VesperOS"); k_strcpy(u[1], h->hostname ? h->hostname() : "vesperos"); k_strcpy(u[2], "0.1"); k_strcpy(u[3], "Aether"); k_strcpy(u[4], "x86_64");
            return vm_copy_to_user(&p->space, a1, u, sizeof u) ? -EFAULT : 0;
        }
        case SYS_gettimeofday: {
            if (!a1) return 0;
            u64 tv[2] = { h->wall_s(), (h->time_ms() % 1000) * 1000 };
            return vm_copy_to_user(&p->space, a1, tv, 16) ? -EFAULT : 0;
        }
        case SYS_clock_gettime: {
            u64 ms = h->time_ms(), ts[2];
            if (a1 == 0) { ts[0] = h->wall_s(); ts[1] = (ms % 1000) * 1000000ull; }
            else if (a1 == 1 || a1 == 4) { ts[0] = ms / 1000; ts[1] = (ms % 1000) * 1000000ull; }
            else return -EINVAL;
            return vm_copy_to_user(&p->space, a2, ts, 16) ? -EFAULT : 0;
        }
        case SYS_arch_prctl: {
            if (a1 == 0x1002) { p->fs_base = a2; if (h->set_fs) h->set_fs(a2); return 0; }          // ARCH_SET_FS: musl's thread pointer
            if (a1 == 0x1003) return vm_copy_to_user(&p->space, a2, &p->fs_base, 8) ? -EFAULT : 0;
            return -EINVAL;
        }
        case SYS_getrandom: {
            u8 b[64]; u64 done = 0, len = a2 > (1u << 16) ? (1u << 16) : a2;
            while (done < len) { u64 n = len - done < sizeof b ? len - done : sizeof b; for (u64 i = 0; i < n; i += 8) { u64 r = rnd(&p->rng); k_memcpy(b + i, &r, n - i < 8 ? n - i : 8); } if (vm_copy_to_user(&p->space, a1 + done, b, n)) return -EFAULT; done += n; }
            return (long)len;
        }
        case SYS_exit: case SYS_exit_group: p->exited = true; p->status = (int)(a1 & 0xFF); return 0;
    }
    p->last_unknown = (long)num;
    return -ENOSYS;
}

#endif   // __x86_64__
