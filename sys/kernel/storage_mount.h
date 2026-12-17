// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_STORAGE_MOUNT_H
#define VESPEROS_STORAGE_MOUNT_H
#include "../include/types.h"
#include "mfsfs.h"

// mounts MFS at /: the disk's "VESPER DATA" partition, or a 4 MiB ram volume if there is none (live boot)
// force_ram skips disk detection (installer boot)
void storage_mount_boot(bool force_ram);
bool storage_mfs_persistent(void);
// empty if all is well, else why / is RAM-only although a disk was expected
const char *storage_mount_note(void);
mfs_t *storage_mfs(void);
u8   *storage_spare_bitmap(void);            // second bitmap, for formatting the install target while /usr is mounted
u64   storage_clock(void);                   // seconds since 1970 from the RTC

// the `mfs` shell command (info | snap | snaps | rollback | delsnap | check | sync)
void  storage_mfs_command(int argc, char **argv);
void  storage_volume_command(int argc, char **argv);   // `volume list|info|snapshot|snapshots|rollback|delete system [name]`

// automatic snapshots (kernel/mfs_autosnap.c, settings in /boot/vesperkrnl/MFS.conf)
// at boot: takes the timed snapshot if one is due, returns its name or NULL
const char *storage_autosnap_boot(void);
int   storage_scrub_boot(void);                           // runs the integrity scrub if its schedule says so: 0 clean or not due, <0 damage
bool  storage_scrub_ran(void);
mfs_t *storage_root_mfs(void);                            // the persistent root volume, NULL when / is the RAM volume
const char *storage_space_note(void);                     // what the boot-time space check did (empty if nothing)
// after an update (package install/remove): takes an "upd-" snapshot unless the config turns that off
void  storage_autosnap_update(void);

// small text files in the volume
int   storage_file_read(const char *path, char *buf, int max);          // bytes or <0
int   storage_file_write(const char *path, const char *text);           // replaces content, commits
bool  storage_exists(const char *path);                                  // a file or directory is there
int   storage_touch(const char *path);                                   // creates an empty file (parents too) if missing, commits; 0 ok
int   storage_remove(const char *path);                                  // removes a file; 0 ok, 1 it was not there, <0 error; commits
// calls cb(name, arg) for every entry of a directory (not . or ..), returns how many, <0 error
int   storage_list(const char *dir, void (*cb)(const char *name, void *arg), void *arg);
#endif
