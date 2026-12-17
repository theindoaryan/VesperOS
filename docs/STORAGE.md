<!-- SPDX-License-Identifier: BSD-3-Clause -->
# VesperOS 1 storage: block layer, AHCI/SATA and NVMe drivers

| Hardware | Driver | Disk names |
|---|---|---|
| SATA SSD/HDD (2.5", 3.5") | `drivers/ahci.c` | `sata0`, `sata1`, ... |
| **M.2 SATA** SSD (M.2 slot, SATA protocol) | `drivers/ahci.c` (same controller) | `sataN` |
| **M.2 NVMe** SSD (and U.2 / PCIe-card NVMe) | `drivers/nvme.c` | `nvme0n1`, `nvme1n1`, ... (controller, namespace) |

An M.2 slot carries *either* SATA *or* NVMe; the drive decides. Both are covered.

## Using it

    lsdisk            controllers + disks (name, size, model, sector size)
    lsdisk -v         plus the driver probe log: why a port or controller was skipped
    blkdump <disk> <lba> [n]     read-only hex dump, e.g. `blkdump nvme0n1 0` shows the MBR / protective MBR
    agni list        the drivers are modules "ahci" and "nvme" (enabled at boot)

At boot each disk gets a line (`[  ok  ] nvme0n1: 476 GiB Samsung SSD ...`). If a controller exists but no disk came up,
the boot screen prints the first probe-log lines; a photo of that is enough to debug on real hardware.

## Layout

    drivers/blk.[ch]     registry of block devices + range-checked read/write/flush + probe log + 64 KiB DMA bounce buffer
    drivers/ahci.[ch]    AHCI 1.3.1: BIOS/OS handoff, per-port start/stop, IDENTIFY, READ/WRITE DMA EXT, FLUSH CACHE EXT
    drivers/nvme.[ch]    NVMe 1.4: reset, admin queue, IDENTIFY (controller, active-NS list, namespace), 1 I/O queue pair, PRP lists
    drivers/hwio.h       MMIO accessors, ms clock, HW_WAIT() bounded polling. The host tests hook these.

All I/O is polled (no interrupts), one command in flight, every wait has a timeout (worst case about 15 s for a command,
up to 20 s for an NVMe controller reset). Interrupts are masked at the device (`GHC.IE=0`, PCI INTx disable).

## Behaviour worth knowing

* **Sector size**: reported as the device gives it (`sector_size`). The installer supports 512-byte sectors only; 4Kn disks are listed but refused.
* **AHCI**: 48-bit LBA drives only (everything since ~2003). ATAPI (optical) and port multipliers are logged and ignored.
  Buffers are used in place for DMA when the controller can address them; odd addresses or >4 GiB buffers on a 32-bit-DMA
  controller are bounced.
* **NVMe**: data always travels through the 64 KiB bounce buffer (PRP1 page aligned, PRP list for >2 pages). Transfers are
  split to the controller's MDTS. Namespaces with extended-LBA metadata are skipped (logged). A command timeout retires the
  controller (no further commands) instead of risking a late completion corrupting a later transfer.
* `reboot` / `halt` send NVMe controllers a normal-shutdown notification first.
* **BAR above 4 GiB**: reachable on the x86_64 kernel (`mmio_map`), not on i686 (logged).

## Not supported (and how it shows up)

* **RAID / Intel RST / VMD mode**: the SATA controller reports as "RAID" and NVMe drives hide behind it. `lsdisk -v` says
  *"set SATA mode to AHCI"*. Change it in the firmware setup (Windows installs on the same disk will then need their driver
  mode changed first).
* USB mass storage (so the boot USB stick is never visible, which is also why the installer cannot overwrite its own media),
  IDE/PATA, SD/eMMC, virtio-blk.
* Hot-plug, interrupts, multiple queues, TRIM, SMART.

## Tests

`make test-storage` runs the real driver code against **simulated** controllers (`tests/storagetest.c`). The simulators
enforce what the specs demand of software (command list / FIS / queue alignment, PRP validity, phase tags, doorbell order,
32-bit DMA limits, even DMA addresses, CC field values) and inject errors (task-file error, NVMe error status, hung
command). 269 checks, run under ASan/UBSan.

**What this does not prove**: that a particular real SSD/controller behaves like the model. AHCI and NVMe have many vendor
quirks; the first run on your hardware is the real test. If it misbehaves, `lsdisk -v` and the debug console (port 0xE9 /
COM1) show every step the driver took.
