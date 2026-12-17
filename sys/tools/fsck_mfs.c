// SPDX-License-Identifier: BSD-3-Clause
// fsck.mfs: checks an MFS volume, written in C on top of the kernel's own MFS code (kernel/mfsfs.c), so it understands exactly what the kernel wrote.
//   fsck.mfs [-v] [-s SECTOR] IMAGE_OR_DISK
// IMAGE_OR_DISK is a whole disk image (the VESPER DATA partition is found through the GPT) or, with -s, a volume that starts at that sector.
// It only reads. Exit status: 0 clean, 2 the volume has damage, 8 it could not be examined. See fsck.mfs(8).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../drivers/blk.h"
#include "../kernel/mfsfs.h"

u32 net_time_ms(void) { return 0; }
void dbg_puts(const char *s) { (void)s; }
u32 df_test_entropy(void) { return 1; }
static u64 clk(void) { return 0; }

typedef struct { FILE *f; u64 base; } img_t;
static int rd(blk_dev_t *d, u64 lba, u32 n, void *b) { img_t *i = d->priv; if (fseeko(i->f, (off_t)((i->base + lba) * 512), SEEK_SET)) return BLK_E_IO; return fread(b, 512, n, i->f) == n ? 0 : BLK_E_IO; }
static int wr(blk_dev_t *d, u64 lba, u32 n, const void *b) { (void)d; (void)lba; (void)n; (void)b; return BLK_E_ARG; }      // read only, always
static int fl(blk_dev_t *d) { (void)d; return 0; }

// the VESPER DATA partition type GUID as it is laid out in a GPT entry (docs/MFS.md)
static const unsigned char VDATA[16] = { 0x56, 0x45, 0x53, 0x50, 0x45, 0x52, 0x4F, 0x53, 0x80, 0x00, 0x4E, 0x45, 0x42, 0x55, 0x4C, 0x41 };

static int find_partition(FILE *f, u64 *first, u64 *count) {
    unsigned char h[512], e[512];
    fseeko(f, 512, SEEK_SET); if (fread(h, 1, 512, f) != 512 || memcmp(h, "EFI PART", 8)) return -1;
    u64 lba = *(u64 *)(h + 72); u32 n = *(u32 *)(h + 80), sz = *(u32 *)(h + 84);
    if (sz < 128 || sz > 512) return -1;
    for (u32 i = 0; i < n && i < 128; i++) {
        u64 off = lba * 512 + (u64)i * sz;
        fseeko(f, (off_t)off, SEEK_SET); if (fread(e, 1, sz, f) != sz) return -1;
        if (!memcmp(e, VDATA, 16)) { *first = *(u64 *)(e + 32); *count = *(u64 *)(e + 40) - *first + 1; return 0; }
    }
    return -1;
}

int main(int argc, char **argv) {
    int verbose = 0; long long sector = -1; const char *path = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v")) verbose = 1;
        else if (!strcmp(argv[i], "-s") && i + 1 < argc) sector = atoll(argv[++i]);
        else if (argv[i][0] == '-') { fprintf(stderr, "usage: fsck.mfs [-v] [-s SECTOR] IMAGE_OR_DISK\n"); return 8; }
        else path = argv[i];
    }
    if (!path) { fprintf(stderr, "usage: fsck.mfs [-v] [-s SECTOR] IMAGE_OR_DISK\n"); return 8; }
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return 8; }
    fseeko(f, 0, SEEK_END); u64 total = (u64)ftello(f) / 512;
    u64 first = 0, count = total;
    if (sector >= 0) { first = (u64)sector; count = total - first; }
    else if (find_partition(f, &first, &count) == 0) { if (verbose) printf("fsck.mfs: VESPER DATA partition at sector %llu, %llu sectors\n", (unsigned long long)first, (unsigned long long)count); }
    else if (verbose) printf("fsck.mfs: no GPT, treating the whole file as a volume\n");

    static img_t im; im.f = f; im.base = 0;
    static blk_dev_t d; memset(&d, 0, sizeof d);
    strcpy(d.name, "image"); d.sectors = total; d.sector_size = 512; d.kind = BLK_KIND_TEST; d.read = rd; d.write = wr; d.flush = fl; d.priv = &im;
    static mfs_t m; static u8 bm[MFS_BITMAP_BYTES];
    int r = mfs_mount(&m, &d, first, count, bm, clk);
    if (r != 0) { printf("fsck.mfs: %s: no usable MFS volume here (error %d): bad label, no valid uberblock, or damaged beyond the last commit\n", path, r); return 8; }
    u64 tot, fr; mfs_statfs(&m, &tot, &fr);
    if (verbose) { printf("volume \"%s\"  transaction group %llu  %d snapshot(s)\n", m.label, (unsigned long long)m.cur_txg, m.nsnaps);
                   printf("blocks: %llu total, %llu free\n", (unsigned long long)tot, (unsigned long long)fr);
                   for (int i = 0; i < m.nsnaps; i++) printf("  snapshot %s\n", m.snaps[i].name); }
    printf("checking every block checksum...\n");
    r = mfs_check(&m);
    if (r == 0) { printf("fsck.mfs: %s: clean (transaction group %llu)\n", path, (unsigned long long)m.cur_txg); return 0; }
    printf("fsck.mfs: %s: DAMAGE FOUND (error %d). Nothing was changed. If the volume has snapshots, 'mfs rollback <name>' returns to one that is still good.\n", path, r);
    return 2;
}
