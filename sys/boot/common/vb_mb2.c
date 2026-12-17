// SPDX-License-Identifier: BSD-3-Clause
// builds the multiboot2 information block the kernels' boot stubs expect in %ebx (spec layout)
#include "vb.h"

static u8 *P;
static u32 O, CAP;
static int OVF;

static void put32(u32 v) { if (O + 4 > CAP) { OVF = 1; return; } for (int i = 0; i < 4; i++) P[O + (u32)i] = (u8)(v >> (8 * i)); O += 4; }
static void put64(u64 v) { put32((u32)v); put32((u32)(v >> 32)); }
static void put8(u8 v) { if (O + 1 > CAP) { OVF = 1; return; } P[O++] = v; }
static void align8(void) { while (O & 7) put8(0); }
static u32 begin(u32 type) { align8(); u32 at = O; put32(type); put32(0); return at; }
static void finish(u32 at) { u32 sz = O - at; for (int i = 0; i < 4; i++) P[at + 4 + (u32)i] = (u8)(sz >> (8 * i)); }
static void putstr(const char *s) { while (*s) put8((u8)*s++); put8(0); }

u32 vb_mb2_build(void *buf, u32 cap, const char *cmdline, const vb_mmap_t *mm, int nmm, const vb_fbinfo_t *fb, u64 efi_systab, const vb_module_t *mods, int nmods) {
    P = buf; CAP = cap; O = 0; OVF = 0;
    put32(0); put32(0);                                         // total size (patched at the end), reserved
    u32 t = begin(1); putstr(cmdline ? cmdline : ""); finish(t);
    t = begin(2); putstr(VB_NAME " " VB_VERSION); finish(t);
    u32 lower = 0, upper = 0;                                    // basic memory info, in KiB
    for (int i = 0; i < nmm; i++) {
        if (mm[i].type != 1) continue;
        if (mm[i].base == 0) lower = (u32)(mm[i].len >> 10 > 640 ? 640 : mm[i].len >> 10);
        else if (mm[i].base == 0x100000) upper = (u32)(mm[i].len >> 10);
    }
    t = begin(4); put32(lower); put32(upper); finish(t);
    for (int i = 0; i < nmods; i++) { t = begin(3); put32(mods[i].start); put32(mods[i].end); putstr(mods[i].name); finish(t); }     // type 3: module
    if (nmm) {
        t = begin(6); put32(24); put32(0);
        for (int i = 0; i < nmm; i++) { put64(mm[i].base); put64(mm[i].len); put32(mm[i].type); put32(0); }
        finish(t);
    }
    if (fb) {
        t = begin(8);
        put64(fb->addr); put32(fb->pitch); put32(fb->w); put32(fb->h); put8(fb->bpp); put8(fb->type); put8(0); put8(0);   // 2 reserved bytes
        if (fb->type == 1) { put8(fb->rpos); put8(fb->rsize); put8(fb->gpos); put8(fb->gsize); put8(fb->bpos); put8(fb->bsize); }
        finish(t);
    }
    if (efi_systab) { t = begin(12); put64(efi_systab); finish(t); }       // EFI 64-bit system table pointer: tells the kernel it was booted via UEFI
    t = begin(0); finish(t);                                                // end tag: type 0, size 8
    align8();
    if (OVF) return 0;
    for (int i = 0; i < 4; i++) P[i] = (u8)(O >> (8 * i));
    return O;
}
