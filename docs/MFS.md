<!-- SPDX-License-Identifier: BSD-3-Clause -->
# MFS - the Mystical File System

Copy-on-write, checksummed, snapshot-able. Source: `kernel/mfsfs.[ch]` (about 1000 lines, no dependencies beyond the block layer).
Independent reader/checker: `tools/mfsck.py` (shares no code with the kernel; the test-suite uses it to verify what the C code wrote).

In the running system the volume is the **root filesystem, mounted at `/`**: on an installed system it is the disk's "VESPER DATA"
partition (persistent), on the live ISO a 4 MiB RAM volume. The kernel's built-in RAM entries (the in-kernel apps in `/bin`, `/etc/motd`...)
are merged with the volume as *union directories*: built-ins are listed first and cannot be shadowed or deleted, everything you create or
install goes to the volume. The volume starts with a Linux-style layout: `/bin /sbin /etc /home /root /tmp /usr/{bin,lib,include,share,local}
/var/{lib/vpkg,cache/vpkg,log} /opt`, and the rest of the tree of hier(7) (docs/man/hier.7.txt).

    mfs info | sync | snaps | check | snap <name> | rollback <name> | delsnap <name>
    ls -l, cd, cat, mkdir, touch, rm, mv, ln -s, stat, echo text > file, sync, wget     (all accept paths; the volume is saved after every command)

## Why it survives power loss

* Nothing reachable from the last committed state is ever overwritten: a block born in an older transaction group is copied
  before it changes, only blocks born in the open transaction are updated in place.
* A commit = flush all new blocks, **then** write one uberblock (8 rotating slots at the start of the volume, mirrored at the
  end), flush again. The uberblock with the highest valid transaction number wins at mount. A torn or lost write can only
  hide the newest commit, never produce a mix of old and new.
* `tests/mfstest.c` cuts power at **every** block write of a mixed workload (create/write/rename/truncate/link/snapshot/rmdir...)
  with three tear patterns (0, 3 or 8 of 8 sectors of the interrupted block landed) and requires the remounted volume to be
  exactly the last committed state or the one after it, and `mfs_check()` clean: 273 simulated power cuts, 0 bad.
* Every block pointer carries the child's CRC32, so a flipped bit anywhere (data, directory, indirect block, inode) is
  reported as an error (`mfs read` returns EUCLEAN, `mfs check` lists it) rather than returned as good data.

## On-disk layout (all integers little-endian, block = 4096 bytes)

    block 0                     label:  "MFS2LBL\0", u32 version=1, u32 blocksize, u64 nblocks, uuid[16], label[32]; CRC32 in the last 4 bytes
    blocks 1..8                 uberblock ring A (slot = txg mod 8)
    blocks 9 .. N-10            data area (everything else lives here, allocated anywhere)
    blocks N-9 .. N-2           uberblock ring B (same slots, written second)
    block N-1                   label copy

    uberblock: "MFS2UBR\0", u64 txg, u64 time, inode-file root pointer (16) + u32 height, u32 inode-file blocks,
               snapshot-table pointer (16), u32 nsnaps, uuid[16]; CRC32 in the last 4 bytes
    block pointer (16 bytes): u64 block (0 = hole), u32 crc32 of the pointed-to block, u32 birth txg
    tree: a "root pointer + height" pair; height 0 = the root is a data block, height h = h levels of indirect blocks with 256
          pointers each (so 256^h blocks, max height 4 = 16 TiB). Holes are null pointers: sparse files cost nothing.
    inode file: the object that holds inodes, 16 per block, 256 bytes each; inode 1 is the root directory
    inode: u32 mode, uid, gid, nlink; u64 size, atime, mtime, ctime; u32 parent (directories); u32 height; block pointer (data tree)
    directory: an object whose data is an array of 256-byte entries: u32 inode (0 = free), u8 type (4 dir, 8 file, 10 symlink),
               u8 name length, name (max 250 bytes). "." and ".." are synthesized, not stored.
    symlink: the target path is the object's data.
    snapshot table: one block, up to 32 entries of 80 bytes: name[32], u64 txg, u64 time, inode-file pointer + height, inode blocks

Free space is not stored: the allocation bitmap is rebuilt at mount by walking the live tree and all snapshot trees.
A block replaced after a snapshot was taken stays allocated for as long as a snapshot born at or after it exists
(`birth <= newest snapshot txg`); deleting a snapshot rebuilds the bitmap and returns exactly what only it held.

## Space and failure behaviour

* About 1.5 % + 64 blocks are reserved for metadata operations, so a full volume can still `rm` (a COW filesystem needs
  free blocks even to delete). Data writes stop at the reserve and return short counts / ENOSPC; they never run out halfway.
* An operation that fails midway (I/O error, checksum error) marks the volume *tainted*: `commit` refuses, and `mfs_abort()`
  returns to the last commit. The shell does this automatically after an error.

## What Linux and BSD programs get from it (and what is still missing)

Provided: 64-bit file sizes, sparse files, mode/uid/gid with setuid/setgid/sticky bits stored, atime/mtime/ctime, hard links with
correct link counts (also directory counts, which `find` trusts), symlinks (up to 16 levels, targets up to 511 bytes), atomic
`rename` (also replacing targets, with the usual ENOTEMPTY/EISDIR/EINVAL rules and loop protection), case-sensitive names to 250
bytes, truncate that reads back zeros, snapshots and rollback. Errors are Linux errno values; the libc layer must map the few
numbers that differ on FreeBSD (e.g. ENOTEMPTY 39 vs 66).

Not provided yet: permission *enforcement* (modes are stored, nothing checks them: there is no user mode yet), extended attributes,
BSD file flags (`chflags`), ACLs, atime updates on read (it is effectively `noatime`), directory hashing (lookups scan the
directory: fine to thousands of entries), volumes over 8 GiB (the bitmap is a fixed 256 KiB; a PMM-backed heap lifts this),
file names longer than 250 bytes, unlinking a file that is still open (there is no open-file table in the kernel yet).

## Automatic snapshots

Configured by `/boot/vesperkrnl/MFS.conf` on the MFS volume (created by the installer; `mfs autosnap` shows the state):

    snapshots_enable="TRUE"            snapshot_interval_days="3"        snapshot_on_change="TRUE"
    snapshot_change_gap_minutes="10"   snapshot_on_update="TRUE"         snapshot_keep_timer="8"   snapshot_keep_change="8"

* **Every 2 days** (`auto-YYYYMMDD-HHMMSS`): checked at boot and after every commit, so the first boot also takes a baseline.
* **After a change** (`chg-...`): when files change, at most one per `snapshot_change_gap_minutes`; **after an update**
  (`upd-...`): every package install or remove, no gap (the existing `vpkg-auto-N` snapshot *before* an install stays).
* Old automatic snapshots rotate out per kind (`keep_timer`, `keep_change`, 1 to 12); snapshots you made by hand are never deleted.
  If the 32-entry table is full of hand-made ones, an automatic one is rotated out to make room.
* Needs a real clock: with the RTC unset (before 2020) nothing is taken. RAM volumes (live ISO) have no snapshots.
* `mfs autosnap` (state, next due), `mfs autosnap now`, `mfs snaps` (with dates), `mfs rollback <name>`, `mfs delsnap <name>`.
