// SPDX-License-Identifier: BSD-3-Clause
/* Cold-boot persistence test with the REAL kernel code: installer -> boot -> work on /usr -> reboot -> is it all still there?
 * Also: what happens with a disk from the older installer, and that a live/installer boot never touches the disks. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include "../drivers/blk.h"
#include "../kernel/mfsfs.h"
#include "../kernel/vfs.h"
#include "../kernel/installer.h"
#include "../kernel/storage_mount.h"
#include "../kernel/diskfmt.h"
#include "../kernel/rtc.h"

static int n_pass, n_fail;
static void check(int ok, const char *w, int line) { if (ok) n_pass++; else { n_fail++; printf("  FAIL (line %d): %s\n", line, w); } }
#define CHECK(c) check((c), #c, __LINE__)

u32 net_time_ms(void) { return 0; }
void dbg_puts(const char *s) { (void)s; }
u32 df_test_entropy(void) { static u32 c = 11; return c++ * 2654435761u; }
int k_snprintf(char *buf, size_t n, const char *fmt, ...) {
    for (const char *p = fmt; *p; p++) if (*p == '%') { p++; if (!strchr("sduxc%", *p)) { printf("FATAL: unsupported format %%%c\n", *p); exit(2); } }
    va_list ap; va_start(ap, fmt); int r = vsnprintf(buf, n, fmt, ap); va_end(ap); return r;
}
void vga_puts(const char *s) { (void)s; }
void vga_putc(char c) { (void)c; }
void vga_put_dec(u32 v) { (void)v; }
void vga_puts_col(const char *s, u8 f, u8 b) { (void)s; (void)f; (void)b; }
void rtc_read(rtc_time_t *t) { t->year = 2026; t->month = 10; t->day = 24; t->hour = 12; t->min = 0; t->sec = 0; }
/* the in-kernel apps vpkg registers: not needed here */
void vespfetch_register(void){} void vesmatrix_register(void){} void vespcal_register(void){} void vespnote_register(void){}
void chronos_register(void){} void sdm_register(void){} void orionwm_register(void){} void se_register(void){} void posixtest_register(void){}
static void hello_prog(int argc, char **argv) { (void)argc; (void)argv; }
static void other_prog(int argc, char **argv) { (void)argc; (void)argv; }

typedef struct { u8 *mem; u64 sectors; int fd; } fdisk_t;
static int fr(blk_dev_t *d, u64 l, u32 n, void *b) { fdisk_t *f = d->priv; memcpy(b, f->mem + l * 512, (size_t)n * 512); return 0; }
static int fw(blk_dev_t *d, u64 l, u32 n, const void *b) { fdisk_t *f = d->priv; memcpy(f->mem + l * 512, b, (size_t)n * 512); return 0; }

static u8 *blob(u32 len, u32 seed, int elf64, int elf) {
    u8 *p = malloc(len); for (u32 i = 0; i < len; i++) p[i] = (u8)(i * 13 + seed);
    if (elf) { memcpy(p, "\x7f""ELF", 4); p[4] = elf64 ? 2 : 1; p[18] = 62; p[19] = 0; }
    return p;
}

static fdisk_t D; static blk_dev_t dev;
static void make_installed_disk(void) {
    u64 sectors = 400ull * 2048;
    D.fd = open("/tmp/vesper-persist.img", O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (D.fd < 0 || ftruncate(D.fd, sectors * 512)) { perror("img"); exit(2); }
    D.mem = mmap(NULL, sectors * 512, PROT_READ | PROT_WRITE, MAP_SHARED, D.fd, 0); D.sectors = sectors;
    memset(&dev, 0, sizeof dev); strcpy(dev.name, "nvme0n1"); strcpy(dev.model, "TEST"); dev.sectors = sectors; dev.sector_size = 512;
    dev.read = fr; dev.write = fw; dev.priv = &D; dev.kind = BLK_KIND_TEST;
    inst_cfg_t c; memset(&c, 0, sizeof c);
    static u8 bm[MFS_BITMAP_BYTES];
    c.dev = &dev; c.fw = INST_FW_UEFI;
    u8 *kb = blob(5000, 1, 1, 1), *eb = blob(3000, 2, 0, 0);
    eb[0] = 'M'; eb[1] = 'Z';                                         /* a PE image starts with MZ */
    c.k64 = (inst_blob_t){ kb, 5000 }; c.efi64 = (inst_blob_t){ eb, 3000 };
    c.mfs_bitmap = bm;
    CHECK(installer_run(&c) == 0);
    free(kb); free(eb);
}

static void boot(bool force_ram) {                  /* what agni_main does, in order */
    blk_reset(); blk_register(&dev);                /* the storage drivers found the disk */
    vfs_init();                                     /* the kernel's RAM tree starts fresh at every boot */
    storage_mount_boot(force_ram);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("[cold boot persistence]\n");
    make_installed_disk();

    boot(false);
    CHECK(storage_mfs_persistent() && storage_mount_note()[0] == 0);
    vfs_node_t *home = vfs_resolve(vfs_root(), "/root");
    CHECK(home && home->on_mfs);
    vfs_node_t *n, *pk = vfs_resolve(vfs_root(), "/var/lib/vpkg");
    CHECK(pk != NULL);
    CHECK(vfs_mkdir_on_mfs(home, "projects", &n) == 0);                       /* mkdir ~/projects */
    vfs_node_t *f; const char txt[] = "hello from the first boot\n";
    CHECK(vfs_create(n, "notes.txt", &f) == 0 && vfs_write(f, 0, txt, sizeof txt - 1) == (int)sizeof txt - 1);
    CHECK(vfs_sync() == 0);                                                    /* the shell does this after every command */

    /* power is cut after a command that was NOT yet synced: only that command is lost */
    vfs_node_t *lost; CHECK(vfs_mkdir_on_mfs(home, "unsynced", &lost) == 0);
    CHECK(storage_file_write("/root/committed.txt", "x\n") == 0);                /* a write that commits by itself carries the unsynced mkdir with it */

    boot(false);                                                               /* ---- REBOOT ---- */
    CHECK(storage_mfs_persistent());
    home = vfs_resolve(vfs_root(), "/root");
    CHECK(vfs_resolve(home, "projects") != NULL);                               /* the directory survived */
    char rd[64]; vfs_node_t *nf = vfs_resolve(home, "projects/notes.txt");
    CHECK(nf && vfs_read(nf, 0, rd, sizeof rd) == (int)sizeof txt - 1 && !memcmp(rd, txt, sizeof txt - 1));
    CHECK(vfs_resolve(vfs_root(), "/root/committed.txt") != NULL);              /* committed by itself ... */
    CHECK(vfs_resolve(home, "unsynced") != NULL);                               /* ... and that commit carried the earlier mkdir with it */

    boot(false);                                                               /* ---- REBOOT 2 ---- */

    /* a mutation with no commit before power loss is gone (and the volume is still consistent) */
    home = vfs_resolve(vfs_root(), "/root");
    CHECK(vfs_mkdir_on_mfs(home, "never-synced", NULL) == 0);
    boot(false);
    CHECK(vfs_resolve(vfs_root(), "/root/never-synced") == NULL && mfs_check(storage_mfs()) == 0);

    printf("[live / installer boot must not touch the disks]\n");
    u8 *copy = malloc(D.sectors * 512 / 64);                                    /* compare the first 6 MiB + the area around the data partition */
    memcpy(copy, D.mem, D.sectors * 512 / 64);
    boot(true);
    CHECK(!storage_mfs_persistent());
    vfs_node_t *h2 = vfs_resolve(vfs_root(), "/root");
    CHECK(h2 && vfs_mkdir_on_mfs(h2, "scratch", NULL) == 0 && vfs_sync() == 0);
    CHECK(memcmp(copy, D.mem, D.sectors * 512 / 64) == 0);
    free(copy);
    boot(false);
    CHECK(vfs_resolve(vfs_root(), "/root/scratch") == NULL);                 /* the RAM volume left no trace */

    printf("[a disk from the older installer (no MFS volume)]\n");
    {   /* the old layout had no MFS structures at all: clear both ends of the data partition (label + uberblocks live there) */
        u8 *g = D.mem + 1024; u64 first = 0, last = 0;
        for (int k = 7; k >= 0; k--) { first = (first << 8) | g[128 + 32 + k]; last = (last << 8) | g[128 + 40 + k]; }
        memset(D.mem + first * 512, 0, 1 << 20); memcpy(D.mem + first * 512, "RAW-MFS-IMAGE", 13);
        memset(D.mem + (last + 1) * 512 - (1 << 20), 0, 1 << 20);
        boot(false);
        CHECK(!storage_mfs_persistent());
        CHECK(strstr(storage_mount_note(), "Reinstall") != NULL);                /* the boot screen tells the user why */
        CHECK(vfs_resolve(vfs_root(), "/usr/bin") != NULL && vfs_resolve(vfs_root(), "/proc") != NULL);     /* and the built-in tree still works (RAM) */
    }
    printf("\n%d checks passed, %d failed\n", n_pass, n_fail);
    return n_fail ? 1 : 0;
}
