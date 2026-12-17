// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_MFSFS_H
#define VESPEROS_MFSFS_H
#include "../include/types.h"
#include "../drivers/blk.h"

// MFS, on-disk copy-on-write fs, spec in docs/MFS.md
// - every 4 KiB block is checksummed by its parent (zfs style)
// - commit flushes new blocks then writes one uberblock, power loss gives old or new state, never a mix
// - free snapshots, rollback, delete
// - posix: 64-bit sizes, sparse files, hard/symlinks, atomic rename, 250-byte names
// errors are negative linux errno values

#define MFS_BLOCK        4096u
#define MFS_NAME_MAX     250
#define MFS_ROOT_INO     1u
#define MFS_MAX_BLOCKS   (1u << 21)              // 8 GiB per volume in this release (bitmap size)
#define MFS_BITMAP_BYTES (MFS_MAX_BLOCKS / 8)
#define MFS_MAX_SNAPS    32
#define MFS_TOFREE       2048

#define MFS_S_IFMT   0170000u
#define MFS_S_IFDIR  0040000u
#define MFS_S_IFREG  0100000u
#define MFS_S_IFLNK  0120000u

#define MFS_OK        0
#define MFS_EPERM    (-1)
#define MFS_ENOENT   (-2)
#define MFS_EIO      (-5)
#define MFS_EEXIST   (-17)
#define MFS_ENOTDIR  (-20)
#define MFS_EISDIR   (-21)
#define MFS_EINVAL   (-22)
#define MFS_EFBIG    (-27)
#define MFS_ENOSPC   (-28)
#define MFS_EMLINK   (-31)
#define MFS_ENAMETOOLONG (-36)
#define MFS_ENOTEMPTY (-39)
#define MFS_ELOOP    (-40)
#define MFS_ECORRUPT (-117)       // checksum mismatch / bad structure (EUCLEAN)

typedef struct { u64 blk; u32 crc; u32 birth; } mfs_bp_t;            // 16 bytes on disk
typedef struct { mfs_bp_t root; u32 height; } mfs_tree_t;

typedef struct {
    char name[32]; u64 txg, time; mfs_tree_t itree; u32 ino_blocks;
} mfs_snap_t;

typedef struct mfs {
    blk_dev_t *dev;
    u64 base;                                   // first sector of the volume on dev
    u32 nblocks, data_start, data_end;
    u64 cur_txg;                                // the open (uncommitted) transaction group
    mfs_tree_t itree;                           // the inode file
    u32 ino_blocks;                             // number of blocks of the inode file in use
    mfs_bp_t snap_bp;
    mfs_snap_t snaps[MFS_MAX_SNAPS];
    int nsnaps;
    u64 max_snap_txg;
    u8 *bitmap;                                 // 1 bit per block: allocated
    u32 alloc_hint;
    u64 tofree[MFS_TOFREE];
    int ntofree;
    bool dirty;
    bool mounted;
    u32 nfree, reserve;                         // free blocks / blocks only metadata ops may use (so a full volume can still delete)
    bool hold_reserve;                          // true while a data write is allocating: it must leave `reserve` untouched
    bool tainted;                               // an operation failed midway: the uncommitted state is unusable
    bool leaked;                                // tofree overflowed: rebuild the bitmap at the next commit
    u64 (*clock)(void);                         // seconds since the epoch
    u8 uuid[16];
    char label[32];
} mfs_t;

typedef struct { u32 ino, mode, uid, gid, nlink; u64 size, atime, mtime, ctime; } mfs_stat_t;
typedef struct { u32 ino; u8 type; char name[MFS_NAME_MAX + 1]; } mfs_dirent_t;   // type: 4 dir, 8 reg, 10 symlink

int  mfs_format(mfs_t *m, blk_dev_t *d, u64 base_lba, u64 sectors, const char *label, u8 *bitmap, u64 (*clock)(void));
int  mfs_mount (mfs_t *m, blk_dev_t *d, u64 base_lba, u64 sectors, u8 *bitmap, u64 (*clock)(void));
int  mfs_commit(mfs_t *m);                      // make everything so far durable and atomic
int  mfs_abort(mfs_t *m);                       // drop everything since the last commit (use after an io error)
int  mfs_unmount(mfs_t *m);                     // commit + detach

int  mfs_lookup (mfs_t *m, u32 dir, const char *name, u32 *ino);
// path walking: absolute paths start at the root, others at `cwd`, follow_last resolves a final symlink
int  mfs_resolve(mfs_t *m, u32 cwd, const char *path, bool follow_last, u32 *ino);
int  mfs_resolve_parent(mfs_t *m, u32 cwd, const char *path, u32 *dir, char name[MFS_NAME_MAX + 1]);

int  mfs_create (mfs_t *m, u32 dir, const char *name, u32 mode, u32 uid, u32 gid, u32 *ino);
int  mfs_mkdir  (mfs_t *m, u32 dir, const char *name, u32 mode, u32 uid, u32 gid, u32 *ino);
int  mfs_symlink(mfs_t *m, u32 dir, const char *name, const char *target, u32 uid, u32 gid, u32 *ino);
int  mfs_link   (mfs_t *m, u32 dir, const char *name, u32 ino);
int  mfs_unlink (mfs_t *m, u32 dir, const char *name);
int  mfs_rmdir  (mfs_t *m, u32 dir, const char *name);
int  mfs_rename (mfs_t *m, u32 odir, const char *oname, u32 ndir, const char *nname);

int  mfs_read    (mfs_t *m, u32 ino, u64 off, void *buf, u32 len);          // bytes read, or <0
int  mfs_write   (mfs_t *m, u32 ino, u64 off, const void *buf, u32 len);    // bytes written, or <0
int  mfs_truncate(mfs_t *m, u32 ino, u64 size);
int  mfs_readlink(mfs_t *m, u32 ino, char *buf, u32 n);                     // NUL-terminated, returns length

int  mfs_stat (mfs_t *m, u32 ino, mfs_stat_t *st);
int  mfs_chmod(mfs_t *m, u32 ino, u32 mode);
int  mfs_chown(mfs_t *m, u32 ino, u32 uid, u32 gid);
int  mfs_utimes(mfs_t *m, u32 ino, u64 atime, u64 mtime);
// cookie starts at 0, returns 1 and fills e, 0 at the end, <0 on error, "." and ".." come first
int  mfs_readdir(mfs_t *m, u32 dir, u32 *cookie, mfs_dirent_t *e);

int  mfs_snapshot(mfs_t *m, const char *name);
int  mfs_snapshot_delete(mfs_t *m, const char *name);
int  mfs_snapshot_rollback(mfs_t *m, const char *name);
int  mfs_snapshot_count(const mfs_t *m);
const mfs_snap_t *mfs_snapshot_at(const mfs_t *m, int i);

// directory layout every new volume starts with (installer and live ram volume)
int  mfs_make_skeleton(mfs_t *m);
int  mfs_make_skeleton_host(mfs_t *m, const char *hostname);   // same, with the host name written to /etc/agni/rc.conf
struct acct_db;
// ... and the accounts: /etc/passwd, /etc/group, /etc/shadow (0600) from `db` (NULL = just root without a password), /etc/aegis.conf,
// and /home/<user> for every ordinary user in db
int  mfs_make_skeleton_acct(mfs_t *m, const char *hostname, const struct acct_db *db);
// same plus the time zone name for /etc/timezone (NULL = UTC)
int  mfs_make_skeleton_full(mfs_t *m, const char *hostname, const char *timezone, const struct acct_db *db);
// the directories and configuration files of hier(7): creates what is missing, never overwrites a file (except the manual pages, which
// follow the kernel). Called after every mount, so a volume from an older release gains the new directories. Does not commit.
int  mfs_ensure_hierarchy(mfs_t *m, const char *hostname, const char *timezone);
void mfs_statfs(const mfs_t *m, u64 *total_blocks, u64 *free_blocks);
int  mfs_check(mfs_t *m);                        // full read-verify of every reachable block
#endif
