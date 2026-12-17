// SPDX-License-Identifier: BSD-3-Clause
// the one thing VesperBoot needs from ISO9660: where a file in the root directory starts. The live ISO carries a FAT image
// (EFIBOOT.IMG); BIOS firmware boots the CD, this finds the image, and the ordinary FAT reader takes over from there.
#include "vb.h"

static u32 g32(const u8 *p) { return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24); }
static char norm(char c) { if (c >= 'a' && c <= 'z') c = (char)(c - 32); return c == '-' ? '_' : c; }

int vb_iso_find(int (*rd2k)(void *, u32, u32, void *), void *ctx, const char *name, u32 *lba, u32 *size) {
    static u8 sec[2048];
    // the volume descriptors start at sector 16: find the primary one (type 1), stop at the terminator (255)
    u32 root_lba = 0, root_len = 0;
    for (u32 s = 16; s < 32; s++) {
        if (rd2k(ctx, s, 1, sec)) return -1;
        if (sec[1] != 'C' || sec[2] != 'D' || sec[3] != '0' || sec[4] != '0' || sec[5] != '1') return -2;
        if (sec[0] == 255) break;
        if (sec[0] == 1) { root_lba = g32(sec + 156 + 2); root_len = g32(sec + 156 + 10); break; }
    }
    if (!root_lba || root_len > (1u << 20)) return -2;
    for (u32 off = 0; off < root_len; off += 2048) {
        if (rd2k(ctx, root_lba + off / 2048, 1, sec)) return -1;
        u32 p = 0;
        while (p < 2048) {
            u32 rl = sec[p];
            if (rl == 0) break;                                  // the rest of this sector is padding: the next record is in the next sector
            if (p + rl > 2048 || rl < 34) return -2;
            u32 nl = sec[p + 32];
            if (!(sec[p + 25] & 2) && nl >= 1) {                 // a file, not a directory
                u32 n = 0; while (n < nl && sec[p + 33 + n] != ';') n++;
                if (n && sec[p + 33 + n - 1] == '.') n--;        // "NAME." for a name without an extension
                const char *w = name; u32 i = 0;
                while (i < n && *w && norm(sec[p + 33 + i]) == norm(*w)) { i++; w++; }
                if (i == n && !*w) { *lba = g32(sec + p + 2); *size = g32(sec + p + 10); return 0; }
            }
            p += rl;
        }
    }
    return -3;
}

// FAT sector reads on a CD: the FAT volume is a file at CD sector `img`, and the CD has 2048-byte sectors (4 FAT sectors each).
// Whole sectors go straight to dst, partial ones through a one-sector buffer. 0 or -1
int vb_cd_read512(int (*rd2k)(void *, u32, u32, void *), void *ctx, u32 img, u32 lba512, u32 n, void *dst) {
    static u8 one[2048];
    u8 *d = dst;
    while (n) {
        u32 cd = img + lba512 / 4, skip = lba512 % 4;
        if (skip == 0 && n >= 4) {
            u32 whole = n / 4;
            if (rd2k(ctx, cd, whole, d)) return -1;
            d += (size_t)whole * 2048; lba512 += whole * 4; n -= whole * 4;
        } else {
            if (rd2k(ctx, cd, 1, one)) return -1;
            u32 take = 4 - skip; if (take > n) take = n;
            memcpy(d, one + skip * 512, (size_t)take * 512);
            d += (size_t)take * 512; lba512 += take; n -= take;
        }
    }
    return 0;
}
