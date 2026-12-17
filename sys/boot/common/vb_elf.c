// SPDX-License-Identifier: BSD-3-Clause
#include "vb.h"

static u16 g16(const u8 *p) { return (u16)(p[0] | (p[1] << 8)); }
static u32 g32(const u8 *p) { return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24); }
static u64 g64(const u8 *p) { return (u64)g32(p) | ((u64)g32(p + 4) << 32); }

#define MIN_LOAD 0x100000ull          // nothing below 1 MiB: the loader, the BIOS data area and the VGA hole live there

// loads the PT_LOAD segments of an ELF32 (i386) or ELF64 (x86_64) executable to their physical addresses
int vb_elf_load(const vb_elf_src_t *s, u32 *entry, u32 *end) {
    u8 h[64];
    if (s->read(s->ctx, 0, h, 64)) return VB_E_ELF;
    if (h[0] != 0x7F || h[1] != 'E' || h[2] != 'L' || h[3] != 'F' || h[5] != 1) return VB_E_ELF;
    int is64 = h[4] == 2;
    if (h[4] != 1 && !is64) return VB_E_ELF;
    if (g16(h + 16) != 2 || g16(h + 18) != (is64 ? 62 : 3)) return VB_E_ELF;           // ET_EXEC, x86_64 / i386
    u64 ent = is64 ? g64(h + 24) : g32(h + 24);
    u64 phoff = is64 ? g64(h + 32) : g32(h + 28);
    u32 phentsz = g16(h + (is64 ? 54 : 42)), phnum = g16(h + (is64 ? 56 : 44));
    if (ent >= 0x100000000ull || phentsz < (is64 ? 56u : 32u) || phnum == 0 || phnum > 32 || phoff > 0xFFFFFFu) return VB_E_ELF;
    u64 top = 0;
    for (u32 i = 0; i < phnum; i++) {
        u8 p[56];
        if (s->read(s->ctx, (u32)phoff + i * phentsz, p, is64 ? 56 : 32)) return VB_E_ELF;
        if (g32(p) != 1) continue;                                                      // PT_LOAD only
        u64 off, pa, fsz, msz;
        if (is64) { off = g64(p + 8); pa = g64(p + 24); fsz = g64(p + 32); msz = g64(p + 40); }
        else      { off = g32(p + 4); pa = g32(p + 12); fsz = g32(p + 16); msz = g32(p + 20); }
        if (msz == 0) continue;
        if (pa < MIN_LOAD || pa + msz > 0x100000000ull || fsz > msz || off > 0xFFFFFFFFull) return VB_E_ADDR;
        if (s->claim && s->claim(s->ctx, pa, fsz, msz)) return VB_E_CLAIM;
        u8 *dst = s->map ? (u8 *)s->map(s->ctx, pa) : (u8 *)(uptr)pa;
        if (!dst) return VB_E_CLAIM;
        if (fsz && s->read(s->ctx, (u32)off, dst, (u32)fsz)) return VB_E_READ;
        if (!s->defer_bss) memset(dst + fsz, 0, (size_t)(msz - fsz));                    // .bss
        if (pa + msz > top) top = pa + msz;
    }
    if (!top) return VB_E_ELF;
    *entry = (u32)ent; *end = (u32)top;
    return 0;
}
