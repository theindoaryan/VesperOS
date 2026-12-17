<!-- SPDX-License-Identifier: BSD-3-Clause -->

## Boot loader, accounts, scripting, user programs (this change set)

* **VesperBoot is the only boot loader.** GRUB, `grub.cfg`, `grub-mkrescue` and the GRUB installer payload are gone. The live/installer ISO is built
  by `tools/mkiso.sh` with **xorriso only** (El Torito BIOS image + a FAT32 UEFI image, see docs/BOOTLOADER.md). Not run on firmware or an
  emulator here: expect to debug the first ISO boot.
* **Accounts:** real users, groups, salted iterated SHA-256 password hashes, `/etc/passwd` `/etc/group` `/etc/shadow`, login prompt on installed
  systems, Unix file permission checks in the shell, `adduser passwd su id groups chmod chown`. The installer creates root's password and a first user.
* **aegis:** run one command as another user. `/etc/aegis.conf`, one rule per line, last match wins (aegis.conf(5)).
* **twsh** (the shell, formerly just "the shell"): variables, quoting, `$(...)`, `$((...))`, `if while until for case`, functions, `&&` `||`,
  `>` `>>`, scripts with `#!` (twsh-scripting(7)). No pipes yet.
* **Manual pages** built into the kernel: `man vesperos` to start.
* **Ring 3 (x86_64 only):** physical memory manager, user page tables, ELF loader, Linux x86_64 syscall subset, `/usr/bin/hello`. Host-tested; the
  actual switch to ring 3 (userentry.S) has never run on a CPU. See docs/USERLAND.md.

# VesperOS 1 "Aether" - kernel 0.1

The identity lives in `include/version.h` (name, version, kernel version, codename, hostname). Build artefacts are
`vesperos1.iso`, `vesperkrnl-x86_64` and `vesperkrnl-i686` (the kernel executables, named like `vmlinuz`).

## Remaster 6: init as /sbin/init, /etc/agni/rc.conf, the vesperkrnl kernel, SPDX

* **The init is a file: `/sbin/init`.** The kernel brings up what it needs to read a file (console, PCI, storage drivers, mount `/`),
  then runs `/sbin/init`; `init=<path>` on the kernel command line picks another program. If no init can run, the kernel starts
  an emergency shell instead of hanging. Details in `INIT.md`.
* **`/etc/agni/rc.conf`** is the optional, FreeBSD-style way to take full control: `xhci_enable_init="FALSE"`,
  `hostname="..."`, `boot_wait_network="FALSE"`. Without it nothing changes; `agni enable` still works. `agni conf` shows what is
  in effect and where each setting comes from, `agni conf create` writes the commented template (new volumes already have it).
* **The kernel executable is `vesperkrnl`** (`vesperkrnl-x86_64` and `vesperkrnl-i686` in the build and on the ISO). Installed disks
  get `/BOOT/vesperkrnl` and, with a fallback, `/BOOT/vesperkrnl-fallback`. The installer's FAT writer now writes long file names.
* **SPDX license identifiers** on every source file, checked by `make test-spdx`; the license texts are in `LICENSES/`.
* New tests: `make test-rcconf`, `make test-boot`, long file names in `make test-storage`.
* Not confirmed on real hardware yet.

## Remaster 5: USB keyboards, 2.4 GHz dongles, UEFI

* **xHCI driver rewritten** (`drivers/xhci.c`): firmware ownership handshake before reset (UEFI), every controller on the
  board, composite devices, hot plug, endpoint error recovery, 32/64 byte contexts, correct interrupt endpoint setup, and the
  scratchpad count fix. See `USB.md` for the list and the limits (no hubs, no Bluetooth).
* **`drivers/usbhid.c`**: configuration and report descriptor parsing and a full key decoder (shift, caps lock, ctrl, keypad,
  key repeat), shared by the xHCI and UHCI drivers.
* **`lsusb [-v]`** shows what is plugged in and what the driver did with it.
* New tests: `make test-usbhid`, `make test-xhci` (strict simulated controller). `make verify` checks the new DMA block.
* The installer needs no separate driver list: it installs the same kernels it booted, so every driver above (and the new
  keyboard support in the wizard itself) is on the installed system. The boot menu uses the firmware's keyboard.
* Not confirmed on real hardware yet. The kernel identity (`include/version.h`) is unchanged.

## Remaster: storage drivers and installer

* **Block layer + AHCI/SATA + NVMe drivers** (M.2 SATA and M.2 NVMe both covered): `lsdisk`, `blkdump`. See `STORAGE.md`.
* **Installer** for x86_64 or x86_32, UEFI (GPT) or BIOS (MBR): `install-vesper`, or the "Install VesperOS 1" boot menu entries
  on the ISO. See `INSTALLER.md`, including what is and is not verified.
* `make boot` (the boot loader images for the installer), `make test-storage` (simulated controllers +
  independent disk-image verifier). The kernel identity (`include/version.h`) is unchanged.

## Remaster 4: TCP, MFS as /, vpkg v2

* **TCP stack** (`net/tcp.c`) and **HTTP client** (`net/http.c`): handshake, sliding window, retransmission (RFC 6298), slow start / fast
  retransmit, one out-of-order block, zero-window probing, graceful close. `wget <http://url> [file]`, `tcpstat`. No TLS yet (https:// is
  reported, not attempted). Tested on a lossy simulated wire (`make test-tcp`) and against the real Linux kernel's TCP through a TUN
  device (`make test-interop`, needs root).
* **MFS is now the root filesystem (`/`)**, merged with the kernel's built-in RAM entries (union directories). Linux-style layout.
* **vpkg v2**: `.vpk` packages (ustar tar, apk-style: `.PKGINFO`, `.FILES` with a SHA-256 per file, payload), `vpkg repo|update|search|info|install|remove|verify|rollback|list`,
  automatic MFS snapshot before every change, dependency ordering, per-package database in `/var/lib/vpkg/db`. Build tools:
  `tools/vpkg-build.py`, `tools/vpkg-repo.py`. A ready-to-push GitHub repo is in `repo-template/`. See `VPKG.md`.
* Installed programs **cannot run yet** (no user mode): see `USERLAND.md`.

## Remaster 3: persistence fixes

* **MFS now commits automatically** after every shell command (and before `reboot`/`halt`); `commit` is an alias of `sync`.
  Before this, nothing reached the disk unless you ran `sync`, and `reboot` did not.
* **`vpkg install/remove` persist** (installed list kept in `/usr/local/etc/vpkg.installed`, restored at boot).
* The shell **starts in `/usr/root`** (persistent); `mkdir` in the RAM tree warns that it will not survive a reboot.
* The boot screen says **why** `/usr` is RAM-only (live ISO, or a disk from the older installer: reinstall).
* `make test-persist`: installer -> boot -> work -> reboot -> verify, with the real kernel code. Plan for vpkg v2: `VPKG.md`.

## Remaster 2: MFS, init, persistence

* **MFS, the Mystical File System** (`MFS.md`): copy-on-write, per-block checksums, atomic commits, free snapshots, POSIX semantics
  (hard/symlinks, sparse files, 64-bit sizes). Mounted at `/usr`: persistent on an installed system, RAM-backed on the live ISO.
  The installer formats the data partition with it.
* **`agni enable <service>`** starts a service and keeps it enabled at every boot (`/var/lib/agni/enabled.list`);
  `agni disable` undoes it; `agni smite` still works as a deprecated alias.
* Shell: paths everywhere (`cd /usr/root/offline_packages`), `touch rm mv ln stat sync mfs`, `echo text > file`.
* Tests: `make test-mfs` (model fuzz, power loss at every write, snapshots, corruption), `make test-vfs`, `tools/mfsck.py`.
* **Not done yet: running Linux/BSD programs.** That needs user mode, processes, syscalls and a userland libc; see `USERLAND.md`.

## What is new since VesperOS 3 (kernel 0.0.9 "Shooting-star")

* **x86_64 kernel.** A 64-bit build alongside the proven 32-bit one, selectable from the boot menu of one ISO
  (see `X86_64.md`). Exception handlers print a register dump instead of silently rebooting.
* **Networking.** A from-scratch IPv4 stack (Ethernet, ARP, IPv4, ICMP, UDP, DHCP, DNS), the `hespernetd` network manager
  and drivers for Realtek RTL8111/8168/8211/8411, Intel e1000, virtio-net and RTL8139 (see `NETWORKING.md`).
  Shell commands: `ifconfig`, `lsnet`, `ping`, `nslookup`, `dhcp`, `hespernetctl`.
* **Framebuffer console no longer "wipes".** The text grid is kept in RAM and painted with wide stores; the framebuffer
  is never read back. Scrolling and `clear` used to sweep down the screen on UEFI because they read video memory.
* **xHCI structures are spec-aligned** (4 KiB-page aligned, so none crosses a page or a 64 KiB boundary in any build),
  which fixes lost events on some layouts, and a boot-time diagnosis is printed if a USB keyboard fails to enumerate.
* 64-bit-clean drivers (DMA addresses, BARs above 4 GiB through `mmio_map`), service-manager fixes, test suites:
  `make test` runs the network, architecture, renderer and image-layout tests.
