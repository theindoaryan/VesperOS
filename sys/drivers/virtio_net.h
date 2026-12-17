// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_VIRTIO_NET_H
#define VESPEROS_VIRTIO_NET_H
#include "pci.h"
// virtio-net over the legacy (transitional) pci io transport, qemu -device virtio-net-pci
// modern-only (virtio 1.0, 0x1041) devices not supported, one instance
int virtio_net_probe(const pci_device_t *d);
#endif
