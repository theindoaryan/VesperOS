// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_INSTALLER_H
#define VESPEROS_INSTALLER_H
#include "../include/types.h"
#include "users.h"
#include "../drivers/blk.h"

// installer core: takes a full config (no prompts) and installs to a block device
// uefi: gpt, p1 = esp (fat32) with VesperBoot (BOOTX64.EFI), vesperboot.conf and the kernels, p2 = "VESPER DATA" (mfs)
// bios: mbr, VesperBoot stage 1 in the MBR, stage 2 at LBA 1.., p1 = fat32 boot (config + kernels), p2 = mfs
// on the boot partition:  /BOOT/vesperboot.conf   /BOOT/vesperkrnl/vesperkrnl   /BOOT/vesperkrnl/vesperkrnl
// installer_ui.c only collects the settings, this file is also built in host tests

typedef enum { INST_FW_BIOS, INST_FW_UEFI } inst_fw_t;

typedef struct { const u8 *data; u32 len; } inst_blob_t;

typedef struct {
    blk_dev_t  *dev;
    inst_fw_t   fw;                 // firmware mode of the target machine
    inst_blob_t base;               // optional: the base system (base.tar). Unpacked onto the new volume so the installed system has /sbin/init, /bin/*, /usr/bin/* ...
    inst_blob_t k64;                // the kernel (vesperkrnl-x86_64 from the ISO). VesperOS 1 is x86_64 only
    inst_blob_t vb_stage1;          // VesperBoot for BIOS: the 512-byte MBR code ("VBS1" at 0x1A8, 0x55AA at the end)
    inst_blob_t vb_stage2;          // VesperBoot stage 2 for BIOS ("VBS2" at offset 4), stored at LBA 1
    inst_blob_t efi64;              // VesperBoot for 64-bit UEFI (BOOTX64.EFI, a PE image)
    char        timezone[48];       // Olson name for /etc/timezone, e.g. "Europe/Berlin"; empty = UTC
    char        hostname[64];       // written to /etc/agni/rc.conf; empty = the default (vesperos1)
    char        root_hash[USER_HASH_MAX];   // root's password as acct_make_hash() made it (empty = root has no password)
    char        user_name[USER_NAME_MAX];   // the first ordinary user, empty = none
    char        user_full[32];
    char        user_hash[USER_HASH_MAX];
    bool        user_admin;                 // in group wheel: may use aegis
    u8         *mfs_bitmap;         // MFS_BITMAP_BYTES of scratch for formatting the data partition
    u64       (*mfs_clock)(void);   // seconds since 1970 for the new volume, or NULL
    u16 year; u8 month, day, hour, min, sec;     // timestamp for the files (0 = unknown -> 2026-01-01)
    void (*log)(int level, const char *msg);     // 0 info, 1 ok, 2 warning, 3 error
} inst_cfg_t;

typedef struct {
    u64 esp_start, esp_sectors;
    u64 data_start, data_sectors;
} inst_plan_t;

#define INST_E_PAYLOAD (-40)        // a required file is missing or malformed
#define INST_E_DISK    (-41)       // disk too small / unsupported sector size
#define INST_E_WRITE   (-42)       // a disk operation failed

// checks everything that can be checked without writing
int installer_plan(const inst_cfg_t *cfg, inst_plan_t *plan);

// performs the installation. 0 on success
int installer_run(const inst_cfg_t *cfg);

// the generated /BOOT/vesperboot.conf text
u32 installer_make_boot_cfg(const inst_cfg_t *cfg, char *out, u32 outsz);

#define INST_STAGE2_MAX (400u * 1024u)   // stage 2 is loaded at 0x8000 and must stay clear of the stack at 0x60000+

// interactive text wizard (installer_ui.c)
int installer_wizard(void);
// prints whether the payload is loaded and which firmware we booted from (`install-vesper --status`)
void installer_status(void);
#endif
