// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_NVME_H
#define VESPEROS_NVME_H
#include "../include/types.h"

// NVMe driver: M.2/U.2/PCIe SSDs, admin + one io queue pair per controller, polled
// each namespace with 512..4096 byte sectors becomes nvme<ctrl>n<nsid> (nvme0n1)

// probes every NVMe controller (after pci_scan()), safe to call twice, returns namespaces registered
int nvme_init(void);

int nvme_module_init(void);     // module hooks for modules.c / `agni enable nvme`
void nvme_module_exit(void);

int nvme_controller_count(void);

// clean shutdown of every controller (CC.SHN), call before reboot/halt
// unusable until the next reset
void nvme_shutdown_all(void);
#endif
