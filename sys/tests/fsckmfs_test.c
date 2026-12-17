// SPDX-License-Identifier: BSD-3-Clause
// makes a small MFS volume image (files, a snapshot) for the fsck.mfs test: fsckmfs_test IMAGE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../drivers/blk.h"
#include "../kernel/mfsfs.h"
u32 net_time_ms(void) { return 0; }
void dbg_puts(const char *s) { (void)s; }
u32 df_test_entropy(void) { static u32 c = 1; return c++ * 2654435761u; }
static u64 clk(void) { return 1000; }
typedef struct { unsigned char *mem; } ram_t;
static int rd(blk_dev_t *d, u64 l, u32 n, void *b) { memcpy(b, ((ram_t *)d->priv)->mem + l * 512, (size_t)n * 512); return 0; }
static int wr(blk_dev_t *d, u64 l, u32 n, const void *b) { memcpy(((ram_t *)d->priv)->mem + l * 512, b, (size_t)n * 512); return 0; }
static int fl(blk_dev_t *d) { (void)d; return 0; }
int main(int argc, char **argv) {
    if (argc < 2) return 1;
    u64 sectors = 8192;                                              /* 4 MiB */
    ram_t r = { calloc(sectors, 512) };
    blk_dev_t d; memset(&d, 0, sizeof d); strcpy(d.name, "ram"); d.sectors = sectors; d.sector_size = 512; d.kind = BLK_KIND_TEST; d.read = rd; d.write = wr; d.flush = fl; d.priv = &r;
    static mfs_t m; static unsigned char bm[MFS_BITMAP_BYTES];
    if (mfs_format(&m, &d, 0, sectors, "fscktest", bm, clk) || mfs_mount(&m, &d, 0, sectors, bm, clk)) return 2;
    u32 dir, f; char data[20000]; for (unsigned i = 0; i < sizeof data; i++) data[i] = (char)('a' + i % 26);
    if (mfs_mkdir(&m, MFS_ROOT_INO, "etc", 0755, 0, 0, &dir) || mfs_create(&m, dir, "hostname", 0644, 0, 0, &f) || mfs_write(&m, f, 0, "vesper\n", 7) < 0) return 3;
    if (mfs_create(&m, MFS_ROOT_INO, "big", 0644, 0, 0, &f) || mfs_write(&m, f, 0, data, sizeof data) < 0 || mfs_commit(&m)) return 4;
    if (mfs_snapshot(&m, "before")) return 5;
    if (mfs_write(&m, f, 0, "CHANGED", 7) < 0 || mfs_commit(&m)) return 6;
    FILE *o = fopen(argv[1], "wb"); fwrite(r.mem, 512, sectors, o); fclose(o);
    return 0;
}
