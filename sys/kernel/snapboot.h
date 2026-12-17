// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_SNAPBOOT_H
#define VESPEROS_SNAPBOOT_H
#include "mfsfs.h"
#include "pager.h"
// Booting from a snapshot. The boot menu has an entry "restore a snapshot" (kernel argument vesper.snapshots): the kernel brings up the keyboard,
// lists the snapshots of the root volume, and the one picked is restored (after a safety snapshot of the current state) before the system restarts.
// vesper.snapshot=<name> (or =newest) does the same without asking. No bootloader code reads MFS: the kernel does it, where the keyboard drivers,
// the screen and the MFS code already are. See mfs(7).
typedef struct { char name[32]; u64 time; bool automatic; } snapboot_item_t;
#define SNAPBOOT_MAX MFS_MAX_SNAPS

int  snapboot_list(mfs_t *m, snapboot_item_t *out, int max);           // newest first; returns how many
// restores `name` ("newest" = the newest snapshot). 0 ok; MFS_ENOENT no such snapshot; MFS_ENOSPC the snapshot table is full of snapshots of yours
// (delete one first). The state being replaced is kept as "before-restore-<time>" so the restore can be undone with 'mfs rollback'.
int  snapboot_restore(mfs_t *m, const char *name, char *safety_name /* 32 bytes, may be NULL */);
// the interactive list: Up/Down, 1-9, Enter restores... returns 1 and fills *chosen when the user picked one, 0 when they chose to boot normally
int  snapboot_menu(mfs_t *m, const pager_env_t *env, char *chosen);
#endif
