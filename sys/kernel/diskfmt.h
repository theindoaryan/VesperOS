// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_DISKFMT_H
#define VESPEROS_DISKFMT_H
#include "../include/types.h"
#include "../drivers/blk.h"

// installer disk formats: CRC32, GPT, MBR, FAT32
// no alloc, no 64-bit division, builds for both kernels

u32  df_crc32(const void *data, u32 len);
void df_random(u8 *out, u32 n);                 // not cryptographic: unique-enough GUIDs and volume IDs
void df_make_guid(u8 out[16]);                  // random (version 4) GUID in on-disk byte order

int  df_zero(blk_dev_t *d, u64 lba, u64 count); // overwrite sectors with zeros

// GPT
typedef struct {
    const u8 *type_guid;                        // 16 bytes, on-disk (mixed-endian) order
    u8        part_guid[16];
    u64       first, last;                      // inclusive LBA range
    const char *name;                           // ASCII, max 35 chars
} gpt_part_t;
extern const u8 DF_GUID_ESP[16];                // EFI System Partition
extern const u8 DF_GUID_VESPER_DATA[16];        // VesperOS data partition (raw MFS image)

// writes protective MBR, primary + backup headers and entries
int df_gpt_write(blk_dev_t *d, const u8 disk_guid[16], const gpt_part_t *parts, int nparts);

// MBR
typedef struct { u8 active; u8 type; u32 first, count; } mbr_part_t;
// builds one 512-byte MBR sector, boot_code = 440 bytes of loader or NULL (zeros)
void df_mbr_build(u8 sector[512], const u8 *boot_code, u32 disk_sig, const mbr_part_t parts[4]);

// FAT32
typedef struct {
    blk_dev_t *dev;
    u64 start;                                  // first sector of the volume
    u32 total, spc, rsvd, fatsz, nclusters;
    u32 data_start;                             // sector offset of cluster 2 from `start`
    u32 next_cluster, used_clusters;
    u16 date, time;                             // FAT timestamps applied to new entries
    u8  fatbuf[512];
    u32 fat_sec;                                // which FAT sector fatbuf holds (0xFFFFFFFF = none)
    bool fat_dirty;
    char label[11];
    u32 volid;
} fat32_t;

#define FAT32_ROOT 2u
int  fat32_format(fat32_t *v, blk_dev_t *d, u64 start, u32 sectors, const char *label, u32 volid);
int  fat32_mkdir(fat32_t *v, u32 parent, const char *name, u32 *cluster_out);
// creates a file of `len` bytes in directory `dir`
int  fat32_put(fat32_t *v, u32 dir, const char *name, const void *data, u32 len);
int  fat32_finish(fat32_t *v);                  // flushes the FAT window, writes FSInfo + backups
void fat32_set_time(fat32_t *v, u16 year, u8 month, u8 day, u8 hour, u8 min, u8 sec);

#define DF_E_NAME   (-20)                       // not a valid file name (fat32_put and fat32_mkdir take long names up to 255 characters)
#define DF_E_FULL   (-21)                       // volume or directory full
#define DF_E_VERIFY (-22)                       // read-back differs from what was written
#define DF_E_GEOM   (-23)                       // volume size unsupported
#endif
