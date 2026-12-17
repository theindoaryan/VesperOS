<!-- SPDX-License-Identifier: BSD-3-Clause -->
# VesperOS 1 installer

Installs VesperOS to an AHCI/SATA or NVMe disk, as **x86_64**, on **UEFI** or **BIOS** machines.

## Running it

1. Build the ISO: `make iso` (this also runs `make payload`, see below).
2. Boot the ISO (VM or USB stick written with `dd`) and pick one of the entries
   * **Install VesperOS 1 Aether (kernel 0.1) - run installer on the 64-bit kernel**
   
   The wizard starts by itself. (This boot mounts a RAM volume as / and does not touch your disks until you confirm.)
3. Answer seven steps: disk, CPU check (VesperOS 1 is x86_64 only), boot mode (UEFI/BIOS, pre-selected from how the ISO booted),
   **time zone** (a region, America/ or Europe/, then a number or part of a name such as `port`; or UTC), **host name** (type one,
   or press Enter for the default `vesperos1`), the accounts, and confirmation by typing the disk's name. The host name goes into
   `/etc/agni/rc.conf` and `/etc/hostname`, the zone into `/etc/timezone` (timezone(5)).
4. Remove the media and `reboot`.

From a normal boot of the ISO, `install-vesper --status` shows what the installer sees; `install-vesper` explains how to
reach the install entry if the payload is not loaded. `install-vesper --packages` keeps the old behaviour (packages + a RAM-only MFS image).

## What it writes

UEFI (GPT):

    p1  FAT32 "VESPER BOOT" (256 MiB; 64 MiB on disks under 1 GiB), type EFI System Partition
          /EFI/BOOT/BOOTX64.EFI                  VesperBoot, found by the firmware's fallback path (no NVRAM entry needed)
          /BOOT/vesperboot.conf                  the boot menu (see BOOTLOADER.md)
          /BOOT/vesperkrnl/vesperkrnl            the kernel executable (the architecture picked in the wizard)
    p2  rest of the disk, type VesperOS data (GUID 56455350-4552-4F53-8000-4E4542554C41): an MFS volume (see MFS.md), up to 8 GiB

BIOS (MBR):

    LBA 0        VesperBoot stage 1 (440 bytes of code) + partition table
    LBA 1..n     VesperBoot stage 2 (about 90 KiB)
    p1  FAT32 (active, type 0x0C) at 1 MiB:  /BOOT/vesperboot.conf, /BOOT/vesperkrnl/vesperkrnl
    p2  type 0xDA: MFS volume

On the MFS volume (the running system's `/`): `/etc/agni/rc.conf` with the host name and the settings in effect, and
`/boot/vesperkrnl/MFS.conf`, the automatic snapshot settings. The kernel has no FAT driver, so that file lives on the MFS
volume under the same `/boot/vesperkrnl/` name as the kernel's directory on the boot partition.

The first menu entry is the architecture you chose. Order of operations: wipe start/end of disk, format and fill the boot
partition (every file is **read back and compared** as it is written), format the data partition as MFS and verify it with `mfs_check`, and only then the
partition table / boot code. An interrupted install therefore leaves an empty disk, never a half-valid bootable one.

## USB keyboards

The wizard runs on the same kernel as the live ISO, so USB keyboards (wired, or a 2.4 GHz dongle) work in it, and the
installed system gets the same drivers: the installer copies the kernel image, there is no separate driver list to keep in
sync. If the keyboard does not respond, run `lsusb -v` once a shell is available (see `USB.md`).

## Safety

* Only disks the drivers found (AHCI/NVMe) are offered. The boot USB stick/CD is not among them.
* The wizard shows each disk's current partition table type and requires typing the disk's name.
* Nothing is written unless all checks pass first (payload present, kernel files really are 32/64-bit ELF, disk >= 128 MiB, 512-byte sectors).

## The payload

The kernel has no filesystem driver, so VesperBoot hands the installer everything as multiboot2 modules: the "Install VesperOS" entries of the
live ISO's menu load `k64`, `k32`, `vbstage1`, `vbstage2` and `bootx64.efi` from the ISO's boot image (see BOOTLOADER.md, "The ISO"). `make boot`
builds the loader images, `make iso` packs them. The wizard offers only the boot modes that have an image. Nothing but VesperBoot is written
to the installed disk.

## Testing

`make test-storage` runs the installer end to end through the AHCI and NVMe drivers into disk images (UEFI and BIOS, with and without a
framebuffer). `tests/instverify.py`, an independent implementation of GPT/MBR/FAT32 parsing, together with `tools/mfsck.py` for the data
partition, then checks the GPT CRCs and backup header, 1 MiB alignment, FAT consistency (both FAT copies, FSInfo, no orphan or cross-linked
clusters, `..` entries, long names for `/BOOT/vesperkrnl`), every file byte for byte, zeroed slack, the stage 1 patch and stage 2 placement,
the host name, time zone and `MFS.conf` on the data volume, and that the base system was unpacked. Refusals (including an invalid host name)
leave the disk untouched. `make test-vb` runs VesperBoot's own code on such a disk: MBR, FAT32 reader, config, ELF loader, menu.

Secure Boot must be off: VesperBoot is not signed. If the installed disk does not boot, the data on it is intact; boot the live ISO and
run the installer again.

## Limits

512-byte-sector disks only; disks over 2 TiB are partitioned fully only in UEFI/GPT mode (BIOS/MBR stops at 2 TiB);
no dual-boot/partition-keeping mode (the whole disk is used); The installed system mounts the MFS volume as `/` and everything on it persists; only the kernel's built-in entries (the in-kernel apps in `/bin`, `/etc/motd`) are rebuilt in RAM at each boot, merged into the same directories.
