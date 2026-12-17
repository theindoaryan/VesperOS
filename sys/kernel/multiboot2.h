// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_MULTIBOOT2_H
#define VESPEROS_MULTIBOOT2_H
#include "../include/types.h"

#define MB2_MAX_MODULES 10
#define MB2_MAX_RAM     64

typedef struct {
    u32 mem_lower_kb, mem_upper_kb; // from the basic-memory-info tag if present, unreliable on big-RAM systems
    bool has_mem;

    struct { u64 base, len; } ram[MB2_MAX_RAM];   // the usable (type 1) regions, for the physical memory manager
    int  nram;

    u64 total_ram_bytes; // sum of all type==1 (available) regions from the full memory-map tag, accurate for any RAM size
    bool has_mmap;

    u64 fb_addr;
    u32 fb_pitch, fb_width, fb_height;
    u8  fb_bpp, fb_type; // fb_type: 0=indexed, 1=RGB, 2=EGA text
    u8  fb_red_pos, fb_red_size, fb_green_pos, fb_green_size, fb_blue_pos, fb_blue_size; // valid when fb_type==1
    bool has_fb;

    // added for the installer
    char cmdline[128];          // kernel command line as the boot loader passes it
    bool booted_uefi;           // an EFI system-table tag (type 11 or 12) was present
    int  mod_count;             // multiboot2 modules (VesperBoot module_N lines, entries with entryN_modules="yes"): the installer payload
    struct { u32 start, end; char name[24]; } mods[MB2_MAX_MODULES];   // name = first word of the module's string
} mb2_info_t;

// mb_info_addr is the physical pointer the boot loader left in ebx
void mb2_parse(u32 mb_info_addr, mb2_info_t *out);

#endif
