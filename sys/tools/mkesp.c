// SPDX-License-Identifier: BSD-3-Clause
// mkesp: builds a FAT32 image with files in it, with the installer's own FAT writer (kernel/diskfmt.c): no mtools needed.
//   mkesp out.img <size in MiB> <dest path>=<source file> ...
// the live ISO carries one as EFIBOOT.IMG: UEFI firmware boots /EFI/BOOT/BOOTX64.EFI from it, and VesperBoot reads the config, the kernels
// and the installer's files from it. It is also the volume the BIOS loader reads from the CD. The size must make a valid FAT32 volume
// (at least 33 MiB with 512-byte clusters), the tool refuses anything smaller.
// built with: gcc tools/mkesp.c kernel/diskfmt.c drivers/blk.c kernel/string.c   (see `make mkesp`)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../drivers/blk.h"
#include "../kernel/diskfmt.h"

u32 df_test_entropy(void) { return 0x56455350u; }          // deterministic volume ids: the same inputs make the same image
u32 net_time_ms(void) { return 0; }
void dbg_puts(const char *s) { (void)s; }

static u8 *mem;
static int rr(blk_dev_t *d, u64 l, u32 n, void *b) { (void)d; memcpy(b, mem + l * 512, (size_t)n * 512); return 0; }
static int rw(blk_dev_t *d, u64 l, u32 n, const void *b) { (void)d; memcpy(mem + l * 512, b, (size_t)n * 512); return 0; }

static struct { char path[128]; u32 cluster; } dirs[32]; static int ndirs;

// the cluster of directory `path` ("/BOOT/vesperkrnl"), creating it and its parents
static int ensure_dir(fat32_t *v, const char *path, u32 *cl) {
    u32 cur = FAT32_ROOT; char acc[128] = "";
    const char *p = path;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        char comp[64]; int n = 0;
        while (*p && *p != '/' && n < 63) comp[n++] = *p++;
        comp[n] = 0;
        strcat(acc, "/"); strcat(acc, comp);
        int found = -1;
        for (int i = 0; i < ndirs; i++) if (!strcmp(dirs[i].path, acc)) found = i;
        if (found >= 0) { cur = dirs[found].cluster; continue; }
        u32 c; int r = fat32_mkdir(v, cur, comp, &c);
        if (r) { fprintf(stderr, "mkesp: mkdir %s failed (%d)\n", acc, r); return -1; }
        strcpy(dirs[ndirs].path, acc); dirs[ndirs].cluster = c; ndirs++; cur = c;
    }
    *cl = cur;
    return 0;
}

#ifndef MKESP_LIB
int main(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "usage: mkesp out.img <MiB> /dest/path=source ...\n"); return 2; }
    u32 mib = (u32)atoi(argv[2]);
    if (mib < 33 || mib > 512) { fprintf(stderr, "mkesp: %u MiB cannot be a valid FAT32 volume (33 to 512)\n", mib); return 2; }
    u32 sectors = mib * 2048;
    mem = calloc(sectors, 512);
    blk_dev_t d; memset(&d, 0, sizeof d); strcpy(d.name, "esp"); d.sectors = sectors; d.sector_size = 512; d.read = rr; d.write = rw; d.kind = BLK_KIND_TEST;
    fat32_t v;
    int r = fat32_format(&v, &d, 0, sectors, "VESPERBOOT", 0x56455350u);
    if (r) { fprintf(stderr, "mkesp: format failed (%d)\n", r); return 1; }
    for (int i = 3; i < argc; i++) {
        char *eq = strchr(argv[i], '=');
        if (!eq) { fprintf(stderr, "mkesp: expected dest=source, got %s\n", argv[i]); return 2; }
        *eq = 0;
        const char *dst = argv[i], *src = eq + 1;
        FILE *f = fopen(src, "rb");
        if (!f) { fprintf(stderr, "mkesp: cannot read %s\n", src); return 1; }
        fseek(f, 0, SEEK_END); long len = ftell(f); fseek(f, 0, SEEK_SET);
        u8 *buf = malloc((size_t)len + 1);
        if (fread(buf, 1, (size_t)len, f) != (size_t)len) { fprintf(stderr, "mkesp: short read of %s\n", src); return 1; }
        fclose(f);
        char dir[128]; strcpy(dir, dst); char *slash = strrchr(dir, '/'); const char *name = dst;
        if (slash) { name = slash + 1; *slash = 0; } else dir[0] = 0;
        u32 cl;
        if (ensure_dir(&v, dir, &cl)) return 1;
        r = fat32_put(&v, cl, name, buf, (u32)len);
        if (r) { fprintf(stderr, "mkesp: writing %s failed (%d)\n", dst, r); return 1; }
        printf("  %-40s %8ld bytes\n", dst, len);
        free(buf);
    }
    if ((r = fat32_finish(&v))) { fprintf(stderr, "mkesp: finish failed (%d)\n", r); return 1; }
    FILE *o = fopen(argv[1], "wb");
    if (!o || fwrite(mem, 512, sectors, o) != sectors) { fprintf(stderr, "mkesp: cannot write %s\n", argv[1]); return 1; }
    fclose(o);
    printf("%s: %u MiB FAT32, %u clusters of %u bytes\n", argv[1], mib, v.nclusters, v.spc * 512);
    return 0;
}
#endif
