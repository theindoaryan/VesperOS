// SPDX-License-Identifier: BSD-3-Clause
#include "../include/version.h"
#include "installer.h"
#include "diskfmt.h"
#include "mfsfs.h"
#include "mfs_untar.h"
#include "string.h"
#include "athenalibc.h"
#include "rc_template.h"

#define MiB_SECT 2048u                          // 1 MiB in 512-byte sectors
#define ESP_BIG  (256u * MiB_SECT)
#define ESP_SMALL (64u * MiB_SECT)
#define BIOS_GAP_SECTORS 2048u                  // sectors 1..2047 hold core.img

static void say(const inst_cfg_t *c, int lvl, const char *m) { if (c->log) c->log(lvl, m); }
static void sayf(const inst_cfg_t *c, int lvl, const char *fmt, u32 a, u32 b) {
    char l[120]; k_snprintf(l, sizeof l, fmt, a, b); say(c, lvl, l);
}

static bool present(const inst_blob_t *b) { return b->data && b->len; }
static int k_memcmp_(const void *a, const void *b, size_t n) { const u8 *x = a, *y = b; for (size_t i = 0; i < n; i++) if (x[i] != y[i]) return 1; return 0; }

// does the blob look like an x86-64 ELF multiboot2 kernel? Catches swapped or truncated files early
static bool looks_like_kernel(const inst_blob_t *b) {
    if (b->len < 64 || b->data[0] != 0x7F || b->data[1] != 'E' || b->data[2] != 'L' || b->data[3] != 'F') return false;
    return b->data[4] == 2 && b->data[18] == 62 && b->data[19] == 0;      // ELFCLASS64, e_machine EM_X86_64
}

int installer_plan(const inst_cfg_t *c, inst_plan_t *plan) {
    if (!c->dev) { say(c, 3, "no target disk selected"); return INST_E_DISK; }
    if (c->dev->sector_size != 512) {
        sayf(c, 3, "disk uses %u-byte sectors; the installer supports 512-byte sectors only", c->dev->sector_size, 0);
        return INST_E_DISK;
    }
    u64 total = c->dev->sectors;
    if (total < 128ull * MiB_SECT) { say(c, 3, "disk is smaller than 128 MiB"); return INST_E_DISK; }

    // payload the chosen options need
    if (!present(&c->k64) || !looks_like_kernel(&c->k64)) {
        say(c, 3, "the x86_64 kernel is missing from the installer payload (or is not an x86_64 ELF)"); return INST_E_PAYLOAD;
    }
    if (c->user_name[0] && (!acct_valid_name(c->user_name) || k_streq(c->user_name, "root") || !c->user_hash[0])) { say(c, 3, "the first user needs a valid name and a password"); return INST_E_PAYLOAD; }
    if (c->hostname[0] && !agni_hostname_ok(c->hostname)) { say(c, 3, "the host name may only contain letters, digits, '-' and '.' (40 characters at most)"); return INST_E_PAYLOAD; }
    if (c->fw == INST_FW_UEFI) {
        if (!present(&c->efi64) || c->efi64.len < 1024 || c->efi64.data[0] != 'M' || c->efi64.data[1] != 'Z') { say(c, 3, "UEFI install needs VesperBoot's BOOTX64.EFI (run 'make boot')"); return INST_E_PAYLOAD; }
    } else {
        if (c->vb_stage1.len != 512 || c->vb_stage1.data[510] != 0x55 || c->vb_stage1.data[511] != 0xAA || k_memcmp_(c->vb_stage1.data + 0x1A8, "VBS1", 4)) {
            say(c, 3, "BIOS install needs VesperBoot's stage 1 (512 bytes, 'VBS1', 0x55AA signature)"); return INST_E_PAYLOAD;
        }
        if (c->vb_stage2.len < 512 || c->vb_stage2.len > INST_STAGE2_MAX || k_memcmp_(c->vb_stage2.data + 4, "VBS2", 4)) { say(c, 3, "BIOS install needs VesperBoot's stage 2 ('VBS2' at offset 4, at most 400 KiB)"); return INST_E_PAYLOAD; }
        if ((c->vb_stage2.len + 511) / 512 > BIOS_GAP_SECTORS - 1) { say(c, 3, "stage 2 does not fit in the 1 MiB gap before the first partition"); return INST_E_PAYLOAD; }
    }

    plan->esp_start = MiB_SECT;
    plan->esp_sectors = (total >= 1024ull * MiB_SECT) ? ESP_BIG : ESP_SMALL;
    plan->data_start = plan->esp_start + plan->esp_sectors;
    u64 end = (c->fw == INST_FW_UEFI) ? total - 34 : total;     // one past the last usable sector
    if (c->fw == INST_FW_BIOS && end > 0xFFFFFFFFull) end = 0xFFFFFFFFull;       // MBR limit: 2 TiB
    end &= ~(u64)(MiB_SECT - 1);                                // align to 1 MiB
    if (end <= plan->data_start + 2ull * MiB_SECT) { say(c, 3, "disk too small for the partition layout"); return INST_E_DISK; }
    plan->data_sectors = end - plan->data_start;
    return 0;
}

// /BOOT/vesperboot.conf

static u32 cat(char *out, u32 outsz, u32 pos, const char *s) {
    while (*s && pos + 1 < outsz) out[pos++] = *s++;
    out[pos] = 0;
    return pos;
}

u32 installer_make_boot_cfg(const inst_cfg_t *c, char *out, u32 outsz) {
    (void)c;
    u32 p = 0;
    out[0] = 0;
    p = cat(out, outsz, p, "# VesperBoot configuration, written by the installer. Safe to edit.\n"
                           "# timeout: seconds before the default entry starts (-1 = wait for a key), default: which entry (1 = the first)\n"
                           "# entryN_title / entryN_kernel / entryN_args: a menu entry. The kernel path is on this partition.\n"
                           "timeout=\"5\"\ndefault=\"1\"\n\n");
    p = cat(out, outsz, p, "entry1_title=\"" VESPER_OS_FULLNAME " " VESPER_CODENAME " (kernel " VESPER_KERNEL_VERSION ") - x86_64\"\n"
                           "entry1_kernel=\"/BOOT/vesperkrnl/vesperkrnl\"\nentry1_args=\"\"\n\n"
                           "entry2_title=\"" VESPER_OS_FULLNAME " - Ring 3 init and login\"\n"
                           "entry2_kernel=\"/BOOT/vesperkrnl/vesperkrnl\"\nentry2_args=\"vesper.ring3\"\n\n"
                           "entry3_title=\"" VESPER_OS_FULLNAME " - restore a snapshot (pick one from a list)\"\n"
                           "entry3_kernel=\"/BOOT/vesperkrnl/vesperkrnl\"\nentry3_args=\"vesper.snapshots\"\n\n");
    return p;
}

// BIOS: stage 1 in the MBR, stage 2 at LBA 1

#define STAGE1_LBA_OFF   0x1AC          // u32: first sector of stage 2
#define STAGE1_COUNT_OFF 0x1B0          // u16: number of sectors

static int write_stage2(const inst_cfg_t *c) {
    u32 len = c->vb_stage2.len, full = len / 512;
    int r = 0;
    if (full && (r = blk_write(c->dev, 1, full, c->vb_stage2.data))) return r;
    if (len % 512) {
        u8 tail[512];
        k_memset(tail, 0, 512);
        k_memcpy(tail, c->vb_stage2.data + (size_t)full * 512, len % 512);
        r = blk_write(c->dev, 1 + full, 1, tail);
    }
    return r;
}

// run

#define CHK(expr, what) do { int _r = (expr); if (_r) { sayf(c, 3, "failed: " what " (%d)", (u32)_r, 0); return INST_E_WRITE; } } while (0)

int installer_run(const inst_cfg_t *c) {
    inst_plan_t pl;
    int r = installer_plan(c, &pl);
    if (r) return r;
    blk_dev_t *d = c->dev;
    bool uefi = c->fw == INST_FW_UEFI;
    const inst_blob_t *main_k = &c->k64;

    say(c, 0, "erasing old partition tables");
    CHK(df_zero(d, 0, BIOS_GAP_SECTORS), "wipe start of disk");
    CHK(df_zero(d, d->sectors - 34, 34), "wipe end of disk");

    say(c, 0, "formatting the boot partition (FAT32)");
    static fat32_t fat;
    u8 rnd[8];
    df_random(rnd, 8);
    u32 volid = (u32)rnd[0] | ((u32)rnd[1] << 8) | ((u32)rnd[2] << 16) | ((u32)rnd[3] << 24);
    CHK(fat32_format(&fat, d, pl.esp_start, (u32)pl.esp_sectors, "VESPER BOOT", volid), "format");

    if (c->year) fat32_set_time(&fat, c->year, c->month, c->day, c->hour, c->min, c->sec);
    u32 dboot, dkrnl;
    CHK(fat32_mkdir(&fat, FAT32_ROOT, "BOOT", &dboot), "mkdir /BOOT");
    // /BOOT/vesperkrnl/ is the kernel executable directory: vesperkrnl is the x86_64 kernel
    // the names are longer than 8.3, fat32 stores them as long file names (the loader reads those)
    CHK(fat32_mkdir(&fat, dboot, "vesperkrnl", &dkrnl), "mkdir /BOOT/vesperkrnl");
    CHK(fat32_put(&fat, dkrnl, "vesperkrnl", main_k->data, main_k->len), "write vesperkrnl");
    sayf(c, 1, "kernel installed (%u bytes)", main_k->len, 0);

    static char cfg[1024];
    u32 cfglen = installer_make_boot_cfg(c, cfg, sizeof cfg);
    CHK(fat32_put(&fat, dboot, "vesperboot.conf", cfg, cfglen), "write vesperboot.conf");
    if (uefi) {
        u32 defi, dbootefi;
        CHK(fat32_mkdir(&fat, FAT32_ROOT, "EFI", &defi), "mkdir /EFI");
        CHK(fat32_mkdir(&fat, defi, "BOOT", &dbootefi), "mkdir /EFI/BOOT");
        CHK(fat32_put(&fat, dbootefi, "BOOTX64.EFI", c->efi64.data, c->efi64.len), "write BOOTX64.EFI");   // the firmware's fallback path: no NVRAM entry needed
    }
    CHK(fat32_finish(&fat), "finish FAT32");
    say(c, 1, "boot partition written and verified");

    // data partition: wipe the first MiB, format as MFS, add the standard dirs
    CHK(df_zero(d, pl.data_start, MiB_SECT), "wipe data partition");
    if (c->mfs_bitmap) {
        static mfs_t vol;
        CHK(mfs_format(&vol, d, pl.data_start, pl.data_sectors, "VESPER DATA", c->mfs_bitmap, c->mfs_clock), "format MFS volume");
        static acct_db_t accts;                                  // a scratch database: the running system's own accounts are not touched
    acct_defaults(&accts);
    if (c->root_hash[0]) k_strcpy(accts.users[0].hash, c->root_hash);
    if (c->user_name[0]) {
        acct_add_user(&accts, c->user_name, (u32)-1, GID_USERS, c->user_full, NULL, NULL);
        k_strcpy(accts.users[accts.nusers - 1].hash, c->user_hash);
        if (c->user_admin) acct_add_member(&accts, "wheel", c->user_name);
    }
    CHK(mfs_make_skeleton_full(&vol, c->hostname[0] ? c->hostname : NULL, c->timezone[0] ? c->timezone : NULL, &accts), "create the MFS directory skeleton and the accounts");
    if (present(&c->base)) {                                                  // the base system: /sbin/init and the programs, so the installed system can run them in ring 3
        say(c, 0, "unpacking the base system onto the volume");
        int nf = mfs_untar(&vol, c->base.data, c->base.len);
        CHK(nf < 0 ? nf : 0, "unpack the base system");
        CHK(mfs_commit(&vol), "commit the base system");
    } else say(c, 2, "no base system in the installer payload: the installed system will only have the kernel's built-in commands");
        CHK(mfs_check(&vol), "verify the MFS volume");
        CHK(mfs_unmount(&vol), "commit the MFS volume");
        say(c, 1, "MFS volume created on the data partition");
    } else say(c, 2, "no scratch memory for MFS: data partition left empty");

    // partition table and boot code go last
    // an interrupted install never leaves a half-bootable disk
    u8 dguid[16], g1[16], g2[16];
    df_make_guid(dguid); df_make_guid(g1); df_make_guid(g2);
    if (uefi) {
        gpt_part_t parts[2];
        k_memset(parts, 0, sizeof parts);
        parts[0].type_guid = DF_GUID_ESP; k_memcpy(parts[0].part_guid, g1, 16);
        parts[0].first = pl.esp_start; parts[0].last = pl.esp_start + pl.esp_sectors - 1; parts[0].name = "VesperOS boot (ESP)";
        parts[1].type_guid = DF_GUID_VESPER_DATA; k_memcpy(parts[1].part_guid, g2, 16);
        parts[1].first = pl.data_start; parts[1].last = pl.data_start + pl.data_sectors - 1; parts[1].name = "VESPER DATA";
        CHK(df_gpt_write(d, dguid, parts, 2), "write GPT");
        say(c, 1, "GPT written");
    } else {
        CHK(write_stage2(c), "write VesperBoot stage 2");
        u8 boot[512];
        k_memcpy(boot, c->vb_stage1.data, 512);
        u32 s2n = (c->vb_stage2.len + 511) / 512;
        boot[STAGE1_LBA_OFF] = 1; boot[STAGE1_LBA_OFF + 1] = boot[STAGE1_LBA_OFF + 2] = boot[STAGE1_LBA_OFF + 3] = 0;
        boot[STAGE1_COUNT_OFF] = (u8)s2n; boot[STAGE1_COUNT_OFF + 1] = (u8)(s2n >> 8);
        mbr_part_t mp[4];
        k_memset(mp, 0, sizeof mp);
        mp[0].active = 1; mp[0].type = 0x0C; mp[0].first = (u32)pl.esp_start; mp[0].count = (u32)pl.esp_sectors;
        mp[1].type = 0xDA; mp[1].first = (u32)pl.data_start; mp[1].count = (u32)pl.data_sectors;
        u8 mbr[512];
        u32 sig = (u32)dguid[0] | ((u32)dguid[1] << 8) | ((u32)dguid[2] << 16) | ((u32)dguid[3] << 24);
        df_mbr_build(mbr, boot, sig, mp);
        CHK(blk_write(d, 0, 1, mbr), "write MBR");
        say(c, 1, "MBR and VesperBoot written");
    }
    CHK(blk_flush(d), "flush the disk cache");

    // read the partition table back
    u8 chk[512];
    CHK(blk_read(d, uefi ? 1 : 0, 1, chk), "read back the partition table");
    if (uefi ? !(chk[0]=='E'&&chk[1]=='F'&&chk[2]=='I'&&chk[3]==' '&&chk[4]=='P') : !(chk[510] == 0x55 && chk[511] == 0xAA)) { say(c, 3, "partition table read-back mismatch"); return INST_E_WRITE; }
    say(c, 1, "installation complete");
    return 0;
}
