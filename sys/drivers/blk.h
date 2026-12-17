// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_BLK_H
#define VESPEROS_BLK_H
#include "../include/types.h"

// block layer: drivers register a blk_dev_t per disk, everything above only sees this
// addressing is in sectors of dev->sector_size (512 on nearly everything)
// sync and polled, returns 0 or a BLK_E* code

#define BLK_MAX_DEVS   16
#define BLK_E_IO       (-1)     // the device reported an error
#define BLK_E_RANGE    (-2)     // LBA/count outside the device
#define BLK_E_TIMEOUT  (-3)     // the device did not answer in time
#define BLK_E_ARG      (-4)     // bad argument (no such device, count 0, read-only, ...)
#define BLK_E_NOSUP    (-5)     // the drive uses a feature this driver does not support

typedef enum { BLK_KIND_SATA, BLK_KIND_NVME, BLK_KIND_TEST } blk_kind_t;

typedef struct blk_dev blk_dev_t;
struct blk_dev {
    char       name[12];                // "sata0", "nvme0n1"
    char       model[44];               // trimmed model string reported by the drive
    char       serial[24];
    blk_kind_t kind;
    u64        sectors;                 // capacity in logical sectors
    u32        sector_size;             // logical sector size in bytes
    int (*read)(blk_dev_t *d, u64 lba, u32 count, void *buf);
    int (*write)(blk_dev_t *d, u64 lba, u32 count, const void *buf);
    int (*flush)(blk_dev_t *d);
    void      *priv;                    // driver-private
};

// registry. blk_register() copies *proto and returns the stored entry
blk_dev_t *blk_register(const blk_dev_t *proto);
int        blk_count(void);
blk_dev_t *blk_get(int i);
blk_dev_t *blk_find(const char *name);
void       blk_reset(void);             // forget every device (host tests)

// range-checked front ends
int blk_read(blk_dev_t *d, u64 lba, u32 count, void *buf);
int blk_write(blk_dev_t *d, u64 lba, u32 count, const void *buf);
int blk_flush(blk_dev_t *d);
const char *blk_strerror(int err);

// capacity as text, e.g. "476 GiB", "238 GiB", "64 MiB"
void blk_size_str(u64 bytes, char *out, size_t n);

// 64 KiB 4 KiB-aligned scratch buffer below 4 GiB for dma bounce, nvme transfers and identify data
// never pass it as a data buffer to blk_read()/blk_write()
#define BLK_BOUNCE_SIZE 65536u
void *blk_bounce(void);

// probe log: short lines on what the storage drivers found or skipped
// shown by lsdisk -v and at boot when a controller has no disk, mirrored to the debug console
void        blk_log(const char *line);
int         blk_log_count(void);
const char *blk_log_at(int i);

#endif
