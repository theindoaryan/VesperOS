// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_AHCI_H
#define VESPEROS_AHCI_H
#include "../include/types.h"

// AHCI (SATA) driver, also M.2 SATA SSDs (M.2 NVMe is nvme.h)
// polled, one command slot, 48-bit LBA dma
// ATAPI and port multipliers are logged, not driven
// disks show up as sata0, sata1, ...

// probes every AHCI controller (after pci_scan()), safe to call twice
// returns the number of disks registered
int ahci_init(void);

int ahci_module_init(void);     // module hooks for modules.c / `agni enable ahci`
void ahci_module_exit(void);

int ahci_controller_count(void);
#endif
