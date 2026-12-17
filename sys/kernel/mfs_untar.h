// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_MFS_UNTAR_H
#define VESPEROS_MFS_UNTAR_H
#include "mfsfs.h"
// Unpacks a ustar archive (the base system: /sbin/init, /bin/*, /usr/bin/*, /etc defaults) straight onto an MFS volume, used by the installer
// so an installed system has its userland on disk. Directories are made, files written with their modes (owner root), symlinks created.
// A file under etc/ that already exists is left alone (the skeleton wrote the host's own configuration). Returns the number of files
// written, or < 0 on a volume error. Does not commit.
int mfs_untar(mfs_t *m, const u8 *tar, u32 len);
#endif
