<!-- SPDX-License-Identifier: BSD-3-Clause -->
# Running Linux and BSD programs on VesperOS: where this stands

**Done:** block drivers (AHCI/NVMe), the installer, MFS as the root filesystem, init (`/sbin/init`, optional `/etc/agni/rc.conf`) with `agni enable`, a path-aware shell,
**a TCP stack + HTTP client (verified against the real Linux kernel)**, and **vpkg v2** (`.vpk` packages, repo index, SHA-256 gate, installer,
rollback). Programs can be downloaded, verified and installed; they cannot run yet.

**Not done: nothing in the kernel can run a program yet.** Everything still runs in ring 0, the "programs" in `/bin` are C
functions compiled into the kernel, and there is no memory manager, scheduler or syscall interface. The following stages are
what turns this into a system that can run `make`, `gcc` or `btop`. They are ordered by dependency; each is useful alone.

| # | Stage | What it adds | How it can be verified |
|---|---|---|---|
| 1 | Physical memory manager + kernel heap on it | memory map from the boot loader, page allocator; lifts the 64 KiB heap and 8 GiB MFS limits | host tests |
| 2 | Paging: per-process address spaces (x86_64) | user/kernel split, page-fault handler | host tests of the table builder + QEMU/real boot |
| 3 | Ring 3, `syscall`/`sysret`, ELF loader, `exec`+wait | first user program (a static hello) | needs a boot test |
| 4 | fd table, file syscalls over MFS, mmap/brk, a Linux-ABI syscall subset | what a libc needs | host tests + boot |
| 5 | libc: the existing POSIX shim made user-space (stdio, malloc, string) over the syscalls; musl later for coverage | static binaries built with a cross-gcc | boot |
| 6 | fork/exec/wait/pipe, scheduler, TTY/termios, signals | shells, `make`, ncurses | boot |
| 7 | vpkg v2: prebuilt static Linux packages from a repo (plan: `VPKG.md`; the `vports` idea was dropped) | `vpkg install <name>` | host tests (M1), then boot |
| 8 | (optional, later) gcc/binutils/gmake as vpkg packages, for on-device compiling | on-device compiling | needs 1 GiB+ RAM, solid fork/mmap |
| 9 | Sockets over the existing net stack, TLS, threads/futex, a minimal /proc | fetching from GitHub, C++ programs, btop | boot |

Linux and FreeBSD *binaries* cannot simply be dropped in: they use different syscall ABIs and are normally linked against
glibc/FreeBSD libc. The workable route is source ports built against VesperOS's own libc and a Linux-compatible syscall subset
(which also lets static Linux binaries run as a by-product); BSD userland tools are ported by source.

The existing in-kernel apps (chronos, orionwm, ...) can only leave the kernel after stage 4.
