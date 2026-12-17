// SPDX-License-Identifier: BSD-3-Clause
// read-only FAT32 for the boot partition: the config file and the kernels. Handles long file names (the installer
// writes /BOOT/vesperkrnl/... as VFAT long names with a ~1 alias), case-insensitive lookup, cluster chains of any length.
#include "vb.h"

static u16 g16(const u8 *p) { return (u16)(p[0] | (p[1] << 8)); }
static u32 g32(const u8 *p) { return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24); }

int vb_fat_mount(vb_fat_t *f, int (*rd)(void *, u32, u32, void *), void *ctx, u32 part) {
    u8 bs[512];
    f->rd = rd; f->ctx = ctx; f->part = part; f->sec_lba = 0xFFFFFFFFu;
    if (rd(ctx, part, 1, bs)) return -1;
    if (bs[510] != 0x55 || bs[511] != 0xAA || g16(bs + 11) != 512) return -2;
    f->spc = bs[13]; f->rsvd = g16(bs + 14); f->nfat = bs[16];
    f->fatsz = g32(bs + 36); f->root = g32(bs + 44);
    if (!f->spc || !f->fatsz || !f->nfat || g16(bs + 17) != 0) return -3;          // FAT32 only: no fixed root directory
    f->data = part + f->rsvd + f->nfat * f->fatsz;
    return 0;
}

static u32 clus_lba(const vb_fat_t *f, u32 c) { return f->data + (c - 2) * f->spc; }

static u32 fat_next(vb_fat_t *f, u32 c) {
    u32 lba = f->part + f->rsvd + (c * 4) / 512;
    if (f->sec_lba != lba) { if (f->rd(f->ctx, lba, 1, f->sec)) return 0x0FFFFFFFu; f->sec_lba = lba; }
    return g32(f->sec + (c * 4) % 512) & 0x0FFFFFFFu;
}
static int is_eoc(u32 c) { return c < 2 || c >= 0x0FFFFFF8u; }

static char lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }
static int ieq(const char *a, const char *b) {
    for (; *a && *b; a++, b++) if (lower(*a) != lower(*b)) return 0;
    return *a == *b;
}

// finds `name` in the directory starting at cluster `dir`
static int dir_find(vb_fat_t *f, u32 dir, const char *name, u32 *first, u32 *size, int *is_dir) {
    static u8 buf[512];
    char lfn[260];
    int have_lfn = 0;
    u8 sum = 0;
    lfn[0] = 0;
    for (u32 cl = dir; !is_eoc(cl); cl = fat_next(f, cl)) {
        for (u32 s = 0; s < f->spc; s++) {
            if (f->rd(f->ctx, clus_lba(f, cl) + s, 1, buf)) return -1;
            for (int i = 0; i < 16; i++) {
                const u8 *e = buf + 32 * i;
                if (e[0] == 0x00) return -2;                                   // end of the directory
                if (e[0] == 0xE5) { have_lfn = 0; continue; }
                if (e[11] == 0x0F) {                                           // long name piece (pieces come last-first)
                    int seq = e[0] & 0x1F;
                    if (seq < 1 || seq > 20) { have_lfn = 0; continue; }
                    if (e[0] & 0x40) { for (int k = 0; k < 260; k++) lfn[k] = 0; have_lfn = 1; sum = e[13]; }
                    if (!have_lfn || e[13] != sum) { have_lfn = 0; continue; }
                    static const u8 off[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
                    for (int j = 0; j < 13; j++) {
                        u16 ch = g16(e + off[j]);
                        int idx = (seq - 1) * 13 + j;
                        if (idx < 255 && ch != 0 && ch != 0xFFFF) lfn[idx] = ch < 128 ? (char)ch : '?';
                    }
                    continue;
                }
                if (e[11] & 0x08) { have_lfn = 0; continue; }                  // volume label
                u8 cs = 0;
                for (int k = 0; k < 11; k++) cs = (u8)(((cs & 1) << 7) + (cs >> 1) + e[k]);
                char sn[13]; int n = 0;
                for (int k = 0; k < 8 && e[k] != ' '; k++) sn[n++] = (char)e[k];
                if (e[8] != ' ') { sn[n++] = '.'; for (int k = 8; k < 11 && e[k] != ' '; k++) sn[n++] = (char)e[k]; }
                sn[n] = 0;
                int hit = (have_lfn && cs == sum && ieq(lfn, name)) || ieq(sn, name);
                have_lfn = 0;
                if (!hit) continue;
                *first = ((u32)g16(e + 20) << 16) | g16(e + 26);
                *size = g32(e + 28);
                *is_dir = (e[11] & 0x10) != 0;
                return 0;
            }
        }
    }
    return -2;
}

int vb_fat_open(vb_fat_t *f, const char *path, vb_file_t *out) {
    u32 cl = f->root, size = 0;
    int is_dir = 1;
    while (*path == '/') path++;
    while (*path) {
        char comp[256]; size_t n = 0;
        while (path[n] && path[n] != '/') { if (n < 255) comp[n] = path[n]; n++; }
        if (n >= 255) return -3;
        comp[n] = 0;
        path += n;
        while (*path == '/') path++;
        if (!is_dir) return -2;
        u32 nf;
        int r = dir_find(f, cl, comp, &nf, &size, &is_dir);
        if (r) return r;
        cl = nf ? nf : f->root;                                                // ".." of a root child points at 0
    }
    out->first = cl; out->size = is_dir ? 0 : size; out->cur_idx = 0; out->cur_cl = cl;
    return is_dir ? -4 : 0;
}

int vb_fat_read(vb_fat_t *f, vb_file_t *file, u32 off, void *dst, u32 len) {
    if (off >= file->size) return 0;
    if (len > file->size - off) len = file->size - off;
    u32 cb = f->spc * 512, done = 0;
    u32 idx = off / cb;
    if (idx < file->cur_idx || is_eoc(file->cur_cl)) { file->cur_idx = 0; file->cur_cl = file->first; }
    while (file->cur_idx < idx) { file->cur_cl = fat_next(f, file->cur_cl); file->cur_idx++; if (is_eoc(file->cur_cl)) return -1; }
    static u8 tail[512];
    u32 in = off % cb;
    while (done < len) {
        if (is_eoc(file->cur_cl)) return -1;
        u32 sec = in / 512, so = in % 512;
        u32 base = clus_lba(f, file->cur_cl);
        u32 want = len - done;
        if (so) {                                                              // unaligned head: one sector through the bounce
            u32 n = 512 - so; if (n > want) n = want;
            if (f->rd(f->ctx, base + sec, 1, tail)) return -1;
            memcpy((u8 *)dst + done, tail + so, n);
            done += n; in += n;
        } else if (want >= 512) {                                              // whole sectors straight into the destination
            u32 avail = f->spc - sec, ns = want / 512; if (ns > avail) ns = avail;
            if (f->rd(f->ctx, base + sec, ns, (u8 *)dst + done)) return -1;
            done += ns * 512; in += ns * 512;
        } else {                                                               // partial last sector
            if (f->rd(f->ctx, base + sec, 1, tail)) return -1;
            memcpy((u8 *)dst + done, tail, want);
            done += want; in += want;
        }
        if (in >= cb && done < len) { file->cur_cl = fat_next(f, file->cur_cl); file->cur_idx++; in = 0; }
    }
    return (int)done;
}
