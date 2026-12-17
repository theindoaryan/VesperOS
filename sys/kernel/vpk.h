// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_VPK_H
#define VESPEROS_VPK_H
#include "../include/types.h"
#include "mfsfs.h"

// vpkg v2 .vpk packages: ustar tar like alpine's .apk
//   .PKGINFO  pkgname= pkgver= arch= abi= depend= desc= size=
//   .FILES    F <sha256> <mode> <size> <path> | L <target> <path> | D <path>
//   payload   paths relative to /
// nothing is committed until the whole package verifies
// limits: ~32 KiB of .FILES (about 250 entries), 64 KiB db entry (static buffers)

typedef struct {
    int (*read)(void *ctx, u64 off, void *buf, u32 len);          // bytes read, or <0
    void *ctx; u64 size;
} vpk_src_t;

typedef struct { const char *arch; const char *abi_accept; } vpk_sys_t;   // arch "x86_64" (the only one VesperOS 1 runs; a package for another arch is refused), abi_accept: space-separated list, e.g. "linux-static athena"

typedef struct { char name[48], version[32], arch[16], abi[24], depend[160], desc[96]; u32 nfiles; u64 bytes; } vpk_info_t;

#define VPK_E_FORMAT    (-300)   // not a valid .vpk / tar structure
#define VPK_E_SHA       (-301)   // whole-package SHA-256 does not match the index
#define VPK_E_FILESHA   (-302)   // a file's content does not match its .FILES hash
#define VPK_E_ARCH      (-303)   // wrong architecture or ABI for this system
#define VPK_E_CONFLICT  (-304)   // a path already exists and is not owned by this package
#define VPK_E_PATH      (-305)   // unsafe path ('..', absolute, too long ...)
#define VPK_E_UNSUP     (-306)   // tar feature not supported (pax headers, devices ...)
#define VPK_E_IO        (-307)   // volume error / out of space
#define VPK_E_DEPENDS   (-308)   // other installed packages depend on it
#define VPK_E_NOTFOUND  (-309)

// all return 0 / count or a negative VPK_E_*
int  vpk_install(mfs_t *m, const vpk_src_t *src, const u8 *expect_sha256, const vpk_sys_t *sys, vpk_info_t *info, char *err, u32 errsz); // expect_sha256: 32 bytes or NULL
int  vpk_remove (mfs_t *m, const char *name, char *err, u32 errsz);
int  vpk_verify (mfs_t *m, const char *name, int *nbad, char *err, u32 errsz);            // re-hash every installed file
bool vpk_installed(mfs_t *m, const char *name, char *version, u32 versz);
// iterate installed packages: *cookie = 0 first, returns 1 and fills name/version, 0 at the end
int  vpk_list(mfs_t *m, u32 *cookie, char *name, u32 namesz, char *version, u32 versz);

// repository index (see tools/vpkg-repo.py)
typedef struct { char name[48], version[32], arch[16], abi[24], file[96], sha[65], deps[160], desc[96]; u32 size; } vpk_ient_t;
bool vpk_index_find(const char *index, const char *name, vpk_ient_t *out);                 // first P line for `name`
// dependency-ordered install plan, already installed ones skipped
// returns the count written to order[] or a negative error (VPK_E_NOTFOUND sets missing)
int  vpk_plan(mfs_t *m, const char *index, const char *name, char order[][48], int max, char *missing, u32 missz);

// safety net: a snapshot before every change so `vpkg rollback` can undo a whole install/remove
int  vpk_auto_snapshot(mfs_t *m);                      // creates "vpkg-auto-<n>", keeps only the newest 6
int  vpk_rollback(mfs_t *m, char *snapname, u32 n);    // restores the newest vpkg-auto snapshot
#endif
