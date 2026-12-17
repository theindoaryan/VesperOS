# VesperOS 1 - the Unix architecture

The kernel (`vesperkrnl`, Ring 0) and the system (Ring 3) are separate things now, the way they are on FreeBSD:

```
sys/        Ring 0: vesperkrnl, VesperBoot, drivers, host tests, tools/   (the whole former tree, its GNU Makefile unchanged)
lib/libc/   Ring 3: AthenaLibc as libc.a + crt0.o + headers (Linux x86_64 syscall ABI only)
sbin/init   Agni init, PID 1          bin/  twsh  ls  cat  cp  mv  rm  mkdir  touch  uname
usr.bin/    pager  man  se  vespfetch     etc/  rc.conf  twshrc   share/man/  man1 man5 man7 man8
share/mk/   sys.mk bsd.own.mk bsd.prog.mk bsd.lib.mk bsd.subdir.mk bsd.files.mk world.mk gnu.mk
```

## Building

```
bmake world                 # or: gmake world          buildworld buildkernel installworld installkernel distribution base.tar iso
bmake buildworld CC=clang   # userland with clang (or gcc)         KERNEL_MAKE_ARGS="CC=gcc HOSTCC=gcc"  picks the kernel's compiler
bmake DESTDIR=/tmp/root installworld distribution   # stage the system into a directory
```

* One set of directory Makefiles (`PROG=`, `SRCS=`, `.include <bsd.prog.mk>`) serves both makes. bmake reads them natively; for GNU make,
  `share/mk/gnu.mk` strips the `.include` lines and loads the templates, which are written in the syntax the two makes share.
* `buildworld` builds libc into `obj/world` (the sysroot), then every program against it. `base.tar` is the runtime system without the sysroot.
* `sys/Makefile` stays GNU make syntax (the kernel and VesperBoot build); both front ends call it through `gmake`.
* `sys/BSDmakefile` (yours) forwards `bmake` inside `sys/` to GNU make as before.

## Boot

1. VesperBoot loads the kernel and `base.tar` as the multiboot2 module `base` (`entry1_modules`, `module_6`).
2. The kernel mounts the root volume, starts its drivers, **unpacks base.tar** (never overwriting an existing file under /etc), and runs `/sbin/init` as PID 1.
3. `init` reads `/etc/agni/rc.conf` - same file, same `name="value"` format, same `<service>_enable_init` keys - starts the services it lists through
   the `agni()` syscall, then keeps one `twsh` login shell alive on `/dev/tty1`..`tty4`.
4. If `/sbin/init` is missing or fails to load, or the boot argument is `vesper.legacy` / `vesper.install`, the old in-kernel shell/installer runs instead.

## Ring 0 / Ring 3

* Every process has its own 4-level page tables. Its slot 0 holds the process's pages from 0x400000 up and, supervisor-only, the kernel's first 4 MiB
  (code, IDT, GDT, TSS, entry stack - the `.tramp` linker section). The kernel runs on the boot page tables; `arch/x86_64/uentry.S` switches CR3 on every
  SYSCALL and exception and every return. Static non-PIE Linux executables link at 0x400000 and load as they are.
* `struct task` (`kernel/task.h`): pid/ppid, own CR3, own kernel stack, fd table, cwd, brk/mmap state, controlling VT, FPU/SSE state, FS base.
* Syscalls (`kernel/ksyscall.c`, Linux numbers): read write open openat close stat lstat fstat newfstatat lseek mmap munmap mprotect brk ioctl readv writev
  access pipe pipe2 dup dup2 fcntl nanosleep getpid fork vfork clone execve(+#!) exit exit_group wait4 kill uname getcwd chdir rename mkdir rmdir unlink
  getdents64 gettimeofday getrlimit prlimit64 sysinfo arch_prctl(ARCH_SET_FS) clock_gettime time getrandom, rt_sig* (accepted, no handlers), and `0x1000` agni().
* Scheduling is cooperative (interrupts stay off in ring 3; the kernel polls its devices): a task runs until it blocks (read, pipe, wait4, sleep), exits, or
  returns from a syscall; the keyboard is polled at every kernel entry, which is how Ctrl-C reaches a running program.

## Terminals

`kernel/tty.c`: four virtual terminals, each with its own screen, an ANSI subset (cursor moves, erase, colours, save/restore), and a termios line discipline
(canonical/raw, echo, ISIG, ICRNL, ONLCR). Alt+F1..F4 switch (PS/2 keyboard); the screen of the terminal you leave is kept and redrawn. `/dev/tty`, `/dev/tty1..4`,
`/dev/console`, `/dev/null`. Ctrl-C ends the foreground job (exit status 130); the shell hands the terminal to it with TIOCSPGRP.

## twsh configuration (`man twshrc`)

`/etc/twshrc` then `~/.twshrc`: `alias`, `export`, `set prompt`, `set trail on|off`, `set trailchar`, `source`. The trailing cursor is a dim glyph that follows the end of
the line while you type and disappears on Enter.

## Testing

`sys/tools/vtest.py vesperos1.iso "ls /" ...` boots the ISO in QEMU, types into it and prints the VGA text screen. Host suites: `cd sys && gmake test-user test-unixvm ...`.
Programs in Ring 3 are ordinary Linux x86_64 static executables, so `lib/libc` and the userland also run natively on a Linux host.

## Not done yet (be aware)

* `vpkg` and `vesper-install` are still the kernel-embedded versions (`usr.sbin/` is empty). The installer ISO entry still uses the in-kernel installer.
* `libkern` split: the kernel still carries AthenaLibc (`k_*`); only a separate Ring 3 libc exists.
* No preemption, no signal handlers, no threads (`CLONE_VM`), no file-backed mmap, no futex, no sockets for userland (`hespernetd` runs in the kernel).
* Everything runs as root: Unix-mode syscalls do not check file modes or uids yet (the in-kernel shell still does).
* Arrow keys and Alt+Fn work on PS/2 keyboards only (USB HID keyboards give plain characters); the PS/2 mouse wheel is not delivered to terminals, so the pager's mouse
  wheel support (xterm reports) has nothing to react to yet.
* The kernel still starts its own drivers/services before `init`; `init` asks for them again through `agni()`.
