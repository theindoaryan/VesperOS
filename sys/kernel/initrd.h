// SPDX-License-Identifier: BSD-3-Clause
// the base system as a boot module: VesperBoot loads base.tar (module "base"), the kernel unpacks it onto the root volume before PID 1 starts
#ifndef VESPEROS_INITRD_H
#define VESPEROS_INITRD_H
#include "../include/types.h"
bool initrd_present(void);
int  initrd_unpack(void);          // number of files created, or -1 when there is no module / the archive is bad
int  initrd_unpack_mem(const u8 *tar, u32 len);   // the same for a buffer (host tests)
#endif
