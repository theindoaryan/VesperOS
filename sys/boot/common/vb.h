// SPDX-License-Identifier: BSD-3-Clause
// VesperBoot: the VesperOS boot loader, shared parts (BIOS/MBR and UEFI use the same menu, FAT32 reader, ELF loader and multiboot2 builder)
#ifndef VESPERBOOT_H
#define VESPERBOOT_H
#include "../../include/types.h"
#include "../../kernel/string.h"

#define VB_NAME      "VesperBoot"
#define VB_VERSION   "1.0"
#define VB_CONF_PATH "/BOOT/vesperboot.conf"
#define VB_MB2_MAGIC 0x36d76289u

// ---- freestanding libc bits the compiler may call
void *memcpy(void *d, const void *s, size_t n);
void *memmove(void *d, const void *s, size_t n);
void *memset(void *d, int c, size_t n);
int   memcmp(const void *a, const void *b, size_t n);

// ---- boot entries (vesperboot.conf, same syntax as /etc/agni/rc.conf)
#define VB_MAX_ENTRIES 8
#define VB_MAX_MODULES 8
// an entry boots `kernel` with `args`. entryN_modules="yes" also hands the files named by module_M="name=/path" to the kernel
// as multiboot2 modules (the installer needs both kernels and the boot loader images that way: there is no filesystem driver in the kernel)
typedef struct { char title[64]; char kernel[64]; char args[64]; bool modules; } vb_entry_t;
typedef struct { int timeout; int def; int n; vb_entry_t e[VB_MAX_ENTRIES]; int nmods; char mod_name[VB_MAX_MODULES][24]; char mod_path[VB_MAX_MODULES][64]; } vb_config_t;
void vb_conf_defaults(vb_config_t *c);
int  vb_conf_parse(vb_config_t *c, const char *text);       // entries found

// ---- FAT32, read only, long names, one open directory walk at a time
typedef struct {
    int (*rd)(void *ctx, u32 lba, u32 n, void *dst);        // n sectors at absolute `lba` into any linear address
    void *ctx;
    u32 part, spc, rsvd, nfat, fatsz, root, data;           // part/data: absolute sectors
    u8  sec[512]; u32 sec_lba;                               // FAT sector cache
} vb_fat_t;
typedef struct { u32 first, size; u32 cur_idx, cur_cl; } vb_file_t;
int  vb_fat_mount(vb_fat_t *f, int (*rd)(void *, u32, u32, void *), void *ctx, u32 part_lba);   // 0 ok
int  vb_fat_open(vb_fat_t *f, const char *path, vb_file_t *out);                                  // 0 ok, <0 not found
int  vb_fat_read(vb_fat_t *f, vb_file_t *file, u32 off, void *dst, u32 len);                      // bytes read, <0 error

// ---- ELF multiboot2 kernels (ELF32 i386 and ELF64 x86_64)
typedef struct {
    int (*read)(void *ctx, u32 off, void *dst, u32 len);    // file bytes, 0 = ok
    int (*claim)(void *ctx, u64 paddr, u64 fsz, u64 msz);   // may be NULL. UEFI records the segment and gets scratch memory for its file bytes
    void *ctx;
    void *(*map)(void *ctx, u64 paddr);                     // where the file bytes of the segment at `paddr` go. NULL = physical memory is directly addressable
    u8 defer_bss;                                           // 1: do not zero memsz-filesz (the caller zeroes it at the final address)
} vb_elf_src_t;
#define VB_E_ELF   (-30)     // not an x86 ELF executable
#define VB_E_LOAD  (-31)     // generic
#define VB_E_ADDR  (-32)     // a segment is below 1 MiB, above 4 GiB or inconsistent
#define VB_E_READ  (-33)     // the file could not be read
#define VB_E_CLAIM (-34)     // no memory for a segment
int vb_elf_load(const vb_elf_src_t *s, u32 *entry, u32 *end);

// ---- multiboot2 information block
typedef struct { u64 base, len; u32 type; } vb_mmap_t;        // multiboot2 types: 1 usable 2 reserved 3 ACPI 4 NVS 5 bad
typedef struct { u64 addr; u32 pitch, w, h; u8 bpp, type, rpos, rsize, gpos, gsize, bpos, bsize; } vb_fbinfo_t;   // type 1 RGB, 2 EGA text
typedef struct { u32 start, end; char name[24]; } vb_module_t;               // a file the loader placed in memory for the kernel
u32 vb_mb2_build(void *buf, u32 cap, const char *cmdline, const vb_mmap_t *mm, int nmm, const vb_fbinfo_t *fb, u64 efi_systab, const vb_module_t *mods, int nmods);

// ---- ISO9660 (the CD's own filesystem): just enough to find one file's extent, used to locate the FAT boot image on the ISO
// rd2k reads `n` 2048-byte sectors at `lba` into dst. name is matched case-insensitively, ';1' versions ignored, '-' equals '_'
int vb_cd_read512(int (*rd2k)(void *ctx, u32 lba, u32 n, void *dst), void *ctx, u32 img, u32 lba512, u32 n, void *dst);
int vb_iso_find(int (*rd2k)(void *ctx, u32 lba, u32 n, void *dst), void *ctx, const char *name, u32 *lba, u32 *size);

// ---- the screen
typedef struct {
    u8 *fb; u32 pitch, w, h; u8 rpos, gpos, bpos;           // 32 bit pixels; fb == NULL: text mode
    int (*getkey)(void);                                      // -1 none, else VB_K_* or ASCII
    void (*idle)(void);                                       // sleep ~10 ms
    void (*reboot)(void);
    void (*text_put)(int row, int col, char c, u8 attr);      // text fallback, 80x25
} vb_plat_t;
#define VB_K_UP    0x101
#define VB_K_DOWN  0x102
#define VB_K_HOME  0x103
#define VB_K_END   0x104
#define VB_K_ENTER 13
#define VB_K_ESC   27
#define VB_K_BS    8

// runs the menu. returns the entry to boot (index into c->e), -1 = reboot was asked. `args` receives the final kernel arguments
int vb_menu(const vb_plat_t *p, const vb_config_t *c, char *args, size_t argsz, const char *notice);
// the splash/menu drawn once without interaction (used by the host test to render screenshots)
void vb_draw_menu(const vb_plat_t *p, const vb_config_t *c, int sel, int secs_left, const char *notice);
void vb_message(const vb_plat_t *p, const char *msg);          // full-width line at the bottom (errors)
#endif
