// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_E1000_H
#define VESPEROS_E1000_H
#include "pci.h"
// intel 8254x PRO/1000: qemu default nic (82540EM), virtualbox, vmware
// also 82574L (e1000e), experimental, one instance
int e1000_probe(const pci_device_t *d);
#endif
