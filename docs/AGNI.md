# Agni: the init system of VesperOS 1 "Aether"

**Why the name.** Agni is the Hindu deity of fire, the one who carries the offering and the spark. The init process is the first
thing the kernel starts and the thing that "sparks life into the system", so it carries his name. It replaces SysVenus.

**Why the kernel is Aether.** Aether is the invisible foundation that holds everything together: memory, processes, hardware,
filesystems and system calls. The kernel executable is `vesperkrnl`; this is kernel 0.1, codename Aether, in VesperOS 1.

## How it works
1. The kernel (Ring 0) brings up console, memory (at most 16 GiB), PCI, storage, mounts `/`, creates any directory of hier(7) that is
   missing, and runs Agni's kernel stage (reads `/etc/agni/rc.conf` and `/etc/agni/modules.conf`, loads `/services/*.service`,
   starts the enabled ones in dependency order). `/sbin/init` can be replaced with `init=` on the kernel command line.
2. `/sbin/init` (Ring 3, PID 1) prints the same style of boot lines, tells the kernel boot is done, then keeps a login shell on tty1..tty4.
3. Running and enabled are different: `agni start` never enables; `agni enable` creates a file in `/var/lib/agni/enabled/`.
   A definition in `/services` is neither running nor enabled; `DefaultEnabled=true` enables it once, the first time it is seen.

Boot colours: **white** is information, **green** is something that loaded or worked, **red** is something that failed. Service steps
read like FreeBSD's rc: `Starting hespernetd: done` / `Starting hespernetd: FAILED (reason)`. Red lines are never hidden by `verbose_boot`.

Commands: `agni status|list|start|stop|restart|enable|disable|conf`. See agni(8), init(8), rc.conf(5), modules.conf(5),
services.conf(5), agni.service(5). Service dependencies: `Requires=` (pulled in, must start) and `After=` (ordering only) in a
`[Dependencies]` section; cycles and missing requirements are reported and skipped.

## Build (GNU make only; gcc or clang)
    gmake buildworld buildkernel      # or: gmake world   (ends with the ISO)
    gmake CC=clang world
User programs are linked at 0x400000 (`USER_BASE`). Without that, ld.lld links at 0x200000 and the kernel rejects `/sbin/init`
with `error -1000` (`UE_RANGE`). `share/mk/checkbase.sh` fails the build if any program lands below the base.

## Limitations
* `ExecStart=` is not executed: the only service, hespernetd, is inside the kernel. A definition with no kernel program is listed as `[n/a ]`.
* `.ko` loading: `/lib/modules/aether` exists and `modules.conf` selects built-in drivers; there is no module loader.
* Named volumes besides `system`, `volume mount|unmount`, readable `.snapshots` directories, and the bootloader snapshot entry (slot 8).
* A 4 KiB kernel stack (it is 16 KiB; `make stackcheck` lists what blocks the change).
* ACPI power-off on real hardware (QEMU, Bochs and VirtualBox work), `/proc/<pid>/fd`, per-CPU times in `/proc/stat`.
* Linux dynamic ELF loading (PT_INTERP), file-backed mmap, and the rest of section 6/7 of the plan (btop, vtop).
