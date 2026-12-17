// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_MFS_H
#define VESPEROS_MFS_H
#include "../include/types.h"

// vfs tree serializer: header, record table, data blob in one image
// mfs_save() writes into a static ram buffer
// VFS_PROGRAM nodes are skipped, they're code in the kernel image
// the on-disk copy-on-write fs is mfsfs.h

#define MFS_MAGIC0 'M'
#define MFS_MAGIC1 'F'
#define MFS_MAGIC2 'S'
#define MFS_MAGIC3 '1'

typedef struct __attribute__((packed)) {
    char name[32];
    u8   type;        // 0 = directory, 1 = file
    s32  parent_idx;  // 1 for the root record
    u32  data_offset; // offset into the data blob, valid for type==1
    u32  data_len;
} mfs_record_t;

typedef struct __attribute__((packed)) {
    char magic[4];    // "MFS1"
    u32  version;
    u32  record_count;
    u32  data_size;
} mfs_header_t;

// serializes the live vfs tree into the image buffer, returns size in bytes
u32 mfs_save(void);

const u8 *mfs_image_data(void);   // the image built by the last mfs_save() (mfs_image_size() bytes)
u32 mfs_image_size(void);
u32 mfs_record_count(void);

#endif
