// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_RTL8139_H
#define VESPEROS_RTL8139_H
#include "pci.h"
// realtek RTL8139 Fast Ethernet
int rtl8139_probe(const pci_device_t *d);
#endif
