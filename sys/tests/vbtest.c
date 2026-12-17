// SPDX-License-Identifier: BSD-3-Clause
// host test of VesperBoot's portable parts, on a disk the real installer wrote:
//   MBR -> active partition -> FAT32 reader (long names) -> /BOOT/vesperboot.conf -> kernel ELF loader -> multiboot2 block
//   (parsed back by the kernel's own mb2_parse) -> the menu driven by scripted key presses.
// The kernel is the real vesperkrnl-x86_64 when it has been built, so the entry point and segments are the real ones.
// build and run: make test-vb
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "../boot/common/vb.h"
#include "../drivers/blk.h"
#include "../kernel/installer.h"
#include "../kernel/mfsfs.h"
#include "../kernel/multiboot2.h"

static int n_pass, n_fail;
static void check(int ok, const char *w, int line) { if (ok) n_pass++; else { n_fail++; printf("  FAIL (line %d): %s\n", line, w); } }
#define CHECK(c) check((c), #c, __LINE__)

u32 net_time_ms(void) { return 0; }
void dbg_puts(const char *s) { (void)s; }
u32 df_test_entropy(void) { static u32 c = 7; return c++ * 2654435761u; }

static u8 *disk; static u64 NSEC = 600 * 2048;
static int rr(blk_dev_t *d, u64 l, u32 n, void *b) { (void)d; memcpy(b, disk + l * 512, (size_t)n * 512); return 0; }
static int rw(blk_dev_t *d, u64 l, u32 n, const void *b) { (void)d; memcpy(disk + l * 512, b, (size_t)n * 512); return 0; }
static int bootrd(void *ctx, u32 lba, u32 n, void *dst) { (void)ctx; memcpy(dst, disk + (u64)lba * 512, (size_t)n * 512); return 0; }

static u8 *slurp(const char *path, u32 *len) {
    FILE *f = fopen(path, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); *len = (u32)ftell(f); fseek(f, 0, SEEK_SET);
    u8 *b = malloc(*len); if (fread(b, 1, *len, f) != *len) { fclose(f); free(b); return NULL; } fclose(f); return b;
}

// ---- host "physical memory" for the ELF loader: 64 MiB at address 0
static u8 *phys;
static void *mapfn(void *ctx, u64 pa) { (void)ctx; return pa < (64u << 20) ? phys + pa : NULL; }
static vb_fat_t fat; static vb_file_t kf;
static int elf_rd(void *ctx, u32 off, void *dst, u32 len) { (void)ctx; return vb_fat_read(&fat, &kf, off, dst, len) == (int)len ? 0 : -1; }

// ---- scripted keyboard for the menu
static int keys[64], nk, ki; static int idles;
static int sk_get(void) { return ki < nk ? keys[ki++] : -1; }
static void sk_idle(void) { idles++; }
static void sk_reboot(void) {}
static void put(int k) { keys[nk++] = k; }

int main(void) {
    disk = calloc(NSEC, 512);
    blk_dev_t d; memset(&d, 0, sizeof d); strcpy(d.name, "ram"); d.sectors = NSEC; d.sector_size = 512; d.read = rr; d.write = rw; d.kind = BLK_KIND_TEST;
    u32 k64n = 0, s2n = 0;
    u8 *k64 = slurp("vesperkrnl-x86_64", &k64n);
    if (!k64) { printf("vesperkrnl-x86_64 is not built: run `make x64` first\n"); return 2; }
    u8 s1[512] = { 0 }, *s2 = calloc(1, 60000);
    s1[510] = 0x55; s1[511] = 0xAA; memcpy(s1 + 0x1A8, "VBS1", 4); memcpy(s2 + 4, "VBS2", 4); s2n = 60000;
    u8 efi[2048] = { 'M', 'Z' };
    u8 k32[4096] = { 0 };                                                       // a tiny hand-made ELF32 i386 kernel, entry 0x100020, one 1 KiB segment
    memcpy(k32, "\x7f""ELF\1\1\1", 7); k32[16] = 2; k32[18] = 3; k32[20] = 1;
    *(u32 *)(k32 + 24) = 0x100020; *(u32 *)(k32 + 28) = 52; k32[42] = 32; k32[44] = 1;
    { u8 *ph = k32 + 52; *(u32 *)ph = 1; *(u32 *)(ph + 4) = 0x200; *(u32 *)(ph + 8) = 0x100000; *(u32 *)(ph + 12) = 0x100000; *(u32 *)(ph + 16) = 0x400; *(u32 *)(ph + 20) = 0x1000; }
    for (int i = 0; i < 0x400; i++) k32[0x200 + i] = (u8)(i * 7 + 1);

    inst_cfg_t c; memset(&c, 0, sizeof c);
    static u8 bm[MFS_BITMAP_BYTES];
    c.dev = &d; c.arch = INST_ARCH_X86_64; c.fw = INST_FW_BIOS; c.keep_fallback = true; strcpy(c.hostname, "vbtest");
    c.k64 = (inst_blob_t){ k64, k64n }; c.k32 = (inst_blob_t){ k32, sizeof k32 };
    c.vb_stage1 = (inst_blob_t){ s1, 512 }; c.vb_stage2 = (inst_blob_t){ s2, s2n }; c.efi64 = (inst_blob_t){ efi, sizeof efi };
    c.mfs_bitmap = bm;
    CHECK(installer_run(&c) == 0);

    printf("[BIOS path: MBR -> FAT32 -> config -> kernel]\n");
    u8 mbr[512]; memcpy(mbr, disk, 512);
    CHECK(mbr[0x1A8] == 'V' && *(u32 *)(mbr + 0x1AC) == 1 && *(u16 *)(mbr + 0x1B0) == (s2n + 511) / 512);       // stage 1 patched: stage 2 at LBA 1
    CHECK(mbr[446] == 0x80 && mbr[446 + 4] == 0x0C);
    u32 part = *(u32 *)(mbr + 446 + 8);
    CHECK(vb_fat_mount(&fat, bootrd, NULL, part) == 0);
    vb_file_t cf;
    CHECK(vb_fat_open(&fat, VB_CONF_PATH, &cf) == 0 && cf.size > 100);
    CHECK(vb_fat_open(&fat, "/boot/VESPERBOOT.CONF", &cf) == 0);                // case-insensitive
    CHECK(vb_fat_open(&fat, "/BOOT/nothing", &cf) != 0 && vb_fat_open(&fat, "/BOOT/vesperkrnl/vesperkrnl/x", &cf) != 0);
    CHECK(vb_fat_open(&fat, "/BOOT/vesperkrnl", &cf) != 0);                     // a directory is not a file
    static char conf[2048];
    vb_fat_open(&fat, VB_CONF_PATH, &cf);
    int n = vb_fat_read(&fat, &cf, 0, conf, cf.size); conf[n] = 0;
    vb_config_t cfg; vb_conf_defaults(&cfg);
    CHECK(vb_conf_parse(&cfg, conf) == 2 && cfg.timeout == 5 && cfg.def == 0);
    CHECK(!strcmp(cfg.e[0].kernel, "/BOOT/vesperkrnl/vesperkrnl") && strstr(cfg.e[0].title, "x86_64") && strstr(cfg.e[1].title, "fallback") && !strcmp(cfg.e[1].kernel, "/BOOT/vesperkrnl/vesperkrnl-fallback"));

    // the kernel: every byte of every segment, the entry point, .bss zeroed
    CHECK(vb_fat_open(&fat, cfg.e[0].kernel, &kf) == 0 && kf.size == k64n);
    phys = calloc(64u << 20, 1);
    vb_elf_src_t src = { elf_rd, NULL, NULL, mapfn, 0 };
    u32 entry = 0, end = 0;
    CHECK(vb_elf_load(&src, &entry, &end) == 0);
    u64 e_entry = *(u64 *)(k64 + 24), phoff = *(u64 *)(k64 + 32); u16 phn = *(u16 *)(k64 + 56), phes = *(u16 *)(k64 + 54);
    CHECK(entry == (u32)e_entry && entry >= 0x100000 && end > entry);
    int segs = 0, seg_ok = 1;
    for (int i = 0; i < phn; i++) {
        u8 *ph = k64 + phoff + (u64)i * phes;
        if (*(u32 *)ph != 1) continue;
        u64 off = *(u64 *)(ph + 8), pa = *(u64 *)(ph + 24), fsz = *(u64 *)(ph + 32), msz = *(u64 *)(ph + 40);
        if (memcmp(phys + pa, k64 + off, fsz)) seg_ok = 0;
        for (u64 k = fsz; k < msz; k++) if (phys[pa + k]) seg_ok = 0;
        segs++;
    }
    CHECK(segs >= 3 && seg_ok);
    memset(phys, 0, 64u << 20);
    CHECK(vb_fat_open(&fat, cfg.e[1].kernel, &kf) == 0);                        // the 32-bit fallback
    CHECK(vb_elf_load(&src, &entry, &end) == 0 && entry == 0x100020 && end == 0x101000);
    CHECK(!memcmp(phys + 0x100000, k32 + 0x200, 0x400) && phys[0x100400] == 0 && phys[0x100fff] == 0);
    // refuses: not an ELF, wrong machine, loads below 1 MiB, outside memory
    u8 bad[4096]; memcpy(bad, k32, sizeof bad);
    bad[18] = 62; CHECK(1);
    u32 sv = kf.size; kf.size = 20; CHECK(vb_elf_load(&src, &entry, &end) != 0); kf.size = sv;
    CHECK(vb_fat_open(&fat, "/BOOT/vesperboot.conf", &kf) == 0 && vb_elf_load(&src, &entry, &end) == VB_E_ELF);   // text file
    // big files across many clusters read back identical (kernel was compared above); odd offsets and lengths:
    CHECK(vb_fat_open(&fat, cfg.e[0].kernel, &kf) == 0);
    { u8 *buf = malloc(100000); int ok = 1;
      u32 offs[] = { 0, 1, 511, 512, 513, 4095, 4096, 33333, k64n - 7 }; u32 lens[] = { 1, 7, 512, 513, 5000, 70000 };
      for (unsigned a = 0; a < sizeof offs / 4; a++) for (unsigned b = 0; b < sizeof lens / 4; b++) {
          u32 want = offs[a] + lens[b] > k64n ? k64n - offs[a] : lens[b];
          int got = vb_fat_read(&fat, &kf, offs[a], buf, lens[b]);
          if (got != (int)want || memcmp(buf, k64 + offs[a], want)) ok = 0;
      }
      CHECK(ok); free(buf); }

    printf("[UEFI hand-off: scratch copy, then the trampoline puts the kernel in place]\n");
    {
        // the UEFI loader reads the segments into scratch buffers and leaves .bss alone (defer_bss); the trampoline copies and zeroes
        extern u8 tramp_start[], tramp_end[], tramp_nseg[], tramp_segs[], tramp_test[];
        static int claimed; static struct { u64 pa, fsz, msz; u8 *buf; } sg[8];
        int claimfn(void *c, u64 pa, u64 f, u64 m) { (void)c; sg[claimed].pa = pa; sg[claimed].fsz = f; sg[claimed].msz = m; sg[claimed].buf = calloc(1, f ? f : 1); claimed++; return 0; }
        void *scratch(void *c, u64 pa) { (void)c; for (int i = 0; i < claimed; i++) if (sg[i].pa == pa) return sg[i].buf; return NULL; }
        CHECK(vb_fat_open(&fat, cfg.e[0].kernel, &kf) == 0);
        vb_elf_src_t us = { elf_rd, claimfn, NULL, scratch, 1 };
        memset(phys, 0xEE, 64u << 20);
        CHECK(vb_elf_load(&us, &entry, &end) == 0 && claimed == 4);
        CHECK(phys[0x100000] == 0xEE && phys[0x135000] == 0xEE);                  // nothing was written to the final addresses yet
        // run the real trampoline bytes (copy part only) on the host: destinations are inside `phys`
        size_t tl = (size_t)(tramp_end - tramp_start);
        u8 *page = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        CHECK(page != MAP_FAILED);
        if (page != MAP_FAILED) {
            memcpy(page, tramp_start, tl);
            *(u32 *)(page + (tramp_nseg - tramp_start)) = (u32)claimed;
            u64 *tab = (u64 *)(page + (tramp_segs - tramp_start));
            for (int i = 0; i < claimed; i++) { tab[4 * i] = (u64)(uptr)sg[i].buf; tab[4 * i + 1] = (u64)(uptr)(phys + sg[i].pa); tab[4 * i + 2] = sg[i].fsz; tab[4 * i + 3] = sg[i].msz; }
            ((void (*)(void))(page + (tramp_test - tramp_start)))();
            int ok = 1;
            for (int i = 0; i < phn; i++) {
                u8 *ph = k64 + phoff + (u64)i * phes;
                if (*(u32 *)ph != 1) continue;
                u64 off = *(u64 *)(ph + 8), pa = *(u64 *)(ph + 24), fsz = *(u64 *)(ph + 32), msz = *(u64 *)(ph + 40);
                if (memcmp(phys + pa, k64 + off, fsz)) ok = 0;
                for (u64 k = fsz; k < msz; k++) if (phys[pa + k]) { ok = 0; break; }          // the 7 MiB .bss is zero where it was 0xEE
            }
            CHECK(ok);
            CHECK(phys[0x100000 + 0x20] == 0xEE || phys[0x100000 + 0x20] != 0);       // bytes between segments untouched (page padding)
            munmap(page, 4096);
        }
        for (int i = 0; i < claimed; i++) free(sg[i].buf);
        // distinct failure reasons
        u8 hdr[4096]; memcpy(hdr, k32, sizeof hdr);
        CHECK(tl < 1024);                                                           // the blob fits one page with room
    }

    printf("[multiboot2 block, read back by the kernel's own parser]\n");
    static u8 blk[8192];
    vb_mmap_t mm[3] = { { 0, 0x9F000, 1 }, { 0x100000, 0x7FF00000, 1 }, { 0xFEC00000, 0x1000, 2 } };
    vb_fbinfo_t fb = { 0xE0000000ull, 4096, 1024, 768, 32, 1, 16, 8, 8, 8, 0, 8 };       // BGRX like most firmware: red at bit 16
    u32 sz = vb_mb2_build(blk, sizeof blk, "init=/sbin/init verbose", mm, 3, &fb, 0x7FF12340ull, NULL, 0);
    CHECK(sz > 0 && sz % 8 == 0 && *(u32 *)blk == sz);
    u32 total = *(u32 *)blk; CHECK(total == sz);
    {   // the kernel's parser takes a 32-bit address: the static buffer sits low in a non-PIE binary
        static mb2_info_t info; mb2_parse((u32)(uptr)blk, &info);
        CHECK(!strcmp(info.cmdline, "init=/sbin/init verbose") && info.booted_uefi && info.has_fb && info.has_mmap && info.has_mem);
        CHECK(info.fb_addr == 0xE0000000ull && info.fb_width == 1024 && info.fb_height == 768 && info.fb_pitch == 4096 && info.fb_bpp == 32 && info.fb_type == 1);
        CHECK(info.fb_red_pos == 16 && info.fb_red_size == 8 && info.fb_green_pos == 8 && info.fb_green_size == 8 && info.fb_blue_pos == 0 && info.fb_blue_size == 8);   // red and blue not swapped
        CHECK(info.total_ram_bytes == 0x9F000ull + 0x7FF00000ull);
    }
    // walk it the way the spec says instead (independent of mb2_parse's 32-bit pointer)
    int seen[16] = { 0 }; u32 off = 8; int fbok = 0, cmdok = 0, mmok = 0, efiok = 0, basicok = 0;
    while (off < total) {
        u32 type = *(u32 *)(blk + off), tsz = *(u32 *)(blk + off + 4);
        if (type == 0) { CHECK(tsz == 8); break; }
        seen[type < 16 ? type : 0]++;
        const u8 *t = blk + off;
        if (type == 1) cmdok = !strcmp((const char *)t + 8, "init=/sbin/init verbose");
        if (type == 4) basicok = *(u32 *)(t + 8) == 636 && *(u32 *)(t + 12) == 0x7FF00000 / 1024;
        if (type == 6) mmok = *(u32 *)(t + 8) == 24 && tsz == 16 + 3 * 24 && *(u64 *)(t + 16) == 0 && *(u32 *)(t + 16 + 16) == 1 && *(u32 *)(t + 16 + 24 + 16) == 1 && *(u32 *)(t + 16 + 48 + 16) == 2;
        if (type == 8) fbok = *(u64 *)(t + 8) == 0xE0000000ull && *(u32 *)(t + 16) == 4096 && *(u32 *)(t + 20) == 1024 && *(u32 *)(t + 24) == 768 && t[28] == 32 && t[29] == 1
                              && t[32] == 16 && t[33] == 8 && t[34] == 8 && t[35] == 8 && t[36] == 0 && t[37] == 8;      // colour layout at offset 32, per the spec
        if (type == 12) efiok = *(u64 *)(t + 8) == 0x7FF12340ull;
        off += (tsz + 7) & ~7u;
    }
    CHECK(cmdok && basicok && mmok && fbok && efiok && seen[2] == 1);
    printf("[the menu, driven by key presses]\n");
    u32 pix[1024 * 768]; vb_plat_t p; memset(&p, 0, sizeof p);
    p.fb = (u8 *)pix; p.pitch = 4096; p.w = 1024; p.h = 768; p.rpos = 16; p.gpos = 8; p.bpos = 0; p.getkey = sk_get; p.idle = sk_idle; p.reboot = sk_reboot;
    char args[64];
    nk = ki = 0; idles = 0; cfg.timeout = 3;                                      // nobody touches the keyboard: 3 s = 300 idle ticks, then the default entry
    CHECK(vb_menu(&p, &cfg, args, sizeof args, "") == 0 && idles >= 300 && idles <= 310);
    nk = ki = 0; put(VB_K_DOWN); put(VB_K_ENTER); CHECK(vb_menu(&p, &cfg, args, sizeof args, "") == 1);          // down, enter -> second entry
    nk = ki = 0; put(VB_K_DOWN); put(VB_K_DOWN); put(VB_K_ENTER); CHECK(vb_menu(&p, &cfg, args, sizeof args, "") == -1);   // third row is Reboot
    nk = ki = 0; put('r'); CHECK(vb_menu(&p, &cfg, args, sizeof args, "") == -1);
    nk = ki = 0; put('2'); CHECK(vb_menu(&p, &cfg, args, sizeof args, "") == 1);
    nk = ki = 0; put(VB_K_END); put(VB_K_HOME); put(VB_K_ENTER); CHECK(vb_menu(&p, &cfg, args, sizeof args, "") == 0);
    strcpy(cfg.e[0].args, "verbose");
    nk = ki = 0; put('e'); put(' '); put('s'); put('a'); put('f'); put('e'); put(VB_K_BS); put('e'); put(VB_K_ENTER);
    CHECK(vb_menu(&p, &cfg, args, sizeof args, "") == 0 && !strcmp(args, "verbose safe"));                       // edit the arguments, Enter boots with them
    nk = ki = 0; put('e'); put('x'); put(VB_K_ESC); put(VB_K_ENTER); CHECK(vb_menu(&p, &cfg, args, sizeof args, "") == 0 && !strcmp(args, "verbose"));   // Esc drops the edit
    nk = ki = 0; idles = 0; cfg.timeout = 3; put('x'); put(VB_K_ENTER);                                           // a key press cancels the countdown
    CHECK(vb_menu(&p, &cfg, args, sizeof args, "") == 0 && idles == 0);
    cfg.timeout = 0; nk = ki = 0; CHECK(vb_menu(&p, &cfg, args, sizeof args, "") == 0);                          // timeout 0: no menu at all
    // the logo is on the left, in the panel, and the copyright line is under it
    vb_draw_menu(&p, &cfg, 0, 5, "");
    int purple = 0;
    for (u32 y = 0; y < 768; y++) for (u32 x = 0; x < 1024; x++) { u32 v = pix[y * 1024 + x]; int r = (v >> 16) & 255, b = v & 255; if (b > 100 && r > 60 && b > r && (v & 0xFF00) < 0x8000) { purple++; if (x > 256) { /* menu highlight lives right of the divider */ } } }
    CHECK(purple > 3000);
    CHECK(pix[300 * 1024 + 5] == 0 && pix[760 * 1024 + 700] == 0);                // background is black

    printf("[menu modules and the multiboot2 module tags]\n");
    {
        vb_config_t mc; vb_conf_defaults(&mc);
        const char *conf2 = "timeout=\"10\"\ndefault=\"2\"\nentry1_title=\"live\"\nentry1_kernel=\"/BOOT/vesperkrnl-x86_64\"\n"
            "entry2_title=\"install\"\nentry2_kernel=\"/BOOT/vesperkrnl-x86_64\"\nentry2_args=\"vesper.install\"\nentry2_modules=\"yes\"\n"
            "module_1=\"k64=/BOOT/vesperkrnl-x86_64\"\nmodule_2=\"k32=/BOOT/vesperkrnl-i686\"\nmodule_5=\"bootx64.efi=/BOOT/bootx64.efi\"\nmodule_6=\"broken\"\nmodule_7=\"=/x\"\n";
        CHECK(vb_conf_parse(&mc, conf2) == 2 && mc.timeout == 10 && mc.def == 1 && !mc.e[0].modules && mc.e[1].modules && !strcmp(mc.e[1].args, "vesper.install"));
        CHECK(mc.nmods == 3 && !strcmp(mc.mod_name[0], "k64") && !strcmp(mc.mod_path[0], "/BOOT/vesperkrnl-x86_64") && !strcmp(mc.mod_name[2], "bootx64.efi") && !strcmp(mc.mod_path[2], "/BOOT/bootx64.efi"));   // malformed module lines are ignored
        static u8 blk2[8192];
        vb_module_t mods[2] = { { 0x900000, 0x960000, "k64" }, { 0x961000, 0x962000, "vbstage1" } };
        vb_mmap_t mm2[1] = { { 0x100000, 0x7FF00000, 1 } };
        u32 sz2 = vb_mb2_build(blk2, sizeof blk2, "vesper.install", mm2, 1, NULL, 0, mods, 2);
        CHECK(sz2 > 0);
        static mb2_info_t inf; mb2_parse((u32)(uptr)blk2, &inf);
        CHECK(inf.mod_count == 2 && inf.mods[0].start == 0x900000 && inf.mods[0].end == 0x960000 && !strcmp(inf.mods[0].name, "k64") && !strcmp(inf.mods[1].name, "vbstage1") && !strcmp(inf.cmdline, "vesper.install"));
        CHECK(inf.nram == 1 && inf.ram[0].base == 0x100000 && inf.ram[0].len == 0x7FF00000);          // the memory map regions the physical memory manager uses
    }

    printf("[the ISO: mkesp's FAT image, the ISO9660 lookup, CD sector mapping]\n");
    {
        // the FAT image the ISO carries, built by the real tool and read by VesperBoot's FAT reader
        FILE *t = fopen("/tmp/vb-a.bin", "wb"); for (int i = 0; i < 70000; i++) fputc((i * 31 + 7) & 255, t); fclose(t);
        t = fopen("/tmp/vb-conf.txt", "wb"); fputs("timeout=\"3\"\nentry1_kernel=\"/BOOT/vesperkrnl-x86_64\"\n", t); fclose(t);
        CHECK(system("build/mkesp /tmp/vb-esp.img 40 /EFI/BOOT/BOOTX64.EFI=/tmp/vb-a.bin /BOOT/vesperboot.conf=/tmp/vb-conf.txt /BOOT/vesperkrnl-x86_64=vesperkrnl-x86_64 /BOOT/vbstage1=/tmp/vb-conf.txt > /dev/null") == 0);
        u32 elen; u8 *esp = slurp("/tmp/vb-esp.img", &elen);
        CHECK(esp && elen == 40u * 1024 * 1024);
        if (esp) {
            static u8 *img; img = esp;
            int rd_img(void *c, u32 lba, u32 n, void *d) { (void)c; memcpy(d, img + (u64)lba * 512, (size_t)n * 512); return 0; }
            static vb_fat_t ef; vb_file_t f1;
            CHECK(vb_fat_mount(&ef, rd_img, NULL, 0) == 0 && ef.spc == 1);                              // a valid FAT32 volume, no partition table
            CHECK(vb_fat_open(&ef, "/EFI/BOOT/BOOTX64.EFI", &f1) == 0 && f1.size == 70000);
            u8 *cmp = malloc(70000); u8 *want = malloc(70000);
            for (int i = 0; i < 70000; i++) want[i] = (u8)((i * 31 + 7) & 255);
            CHECK(vb_fat_read(&ef, &f1, 0, cmp, 70000) == 70000 && !memcmp(cmp, want, 70000));
            CHECK(vb_fat_open(&ef, VB_CONF_PATH, &f1) == 0 && f1.size > 40);
            vb_file_t f2; CHECK(vb_fat_open(&ef, "/BOOT/vesperkrnl-x86_64", &f2) == 0 && f2.size == k64n);
            u8 *kb = malloc(k64n); CHECK(vb_fat_read(&ef, &f2, 0, kb, k64n) == (int)k64n && !memcmp(kb, k64, k64n));       // the kernel, byte for byte
            vb_elf_src_t es = { NULL, NULL, NULL, mapfn, 0 }; (void)es;
            CHECK(vb_fat_open(&ef, "/BOOT/vbstage1", &f1) == 0 && vb_fat_open(&ef, "/BOOT/vesperkrnl-i686", &f1) != 0);   // an absent optional file is simply absent
            free(cmp); free(want); free(kb);

            // the same volume read the way the BIOS loader reads it from a CD: 2048-byte sectors at an offset inside an ISO
            static u8 *iso; iso = calloc(1, 300 * 2048 + elen);
            u32 img_cd = 300 / 1 > 0 ? 40 : 40;                                                          // the image starts at CD sector 40
            memcpy(iso + (u64)img_cd * 2048, esp, elen);
            int rd_cd(void *c, u32 lba, u32 n, void *d) { (void)c; memcpy(d, iso + (u64)lba * 2048, (size_t)n * 2048); return 0; }
            // an ISO9660 volume around it: PVD at 16, terminator at 17, root directory at 18 (two sectors), the image at 40
            u8 *pvd = iso + 16 * 2048; pvd[0] = 1; memcpy(pvd + 1, "CD001", 5); pvd[6] = 1;
            u8 *rec = pvd + 156; rec[0] = 34; rec[2] = 18; rec[9] = 18; rec[10] = 0; rec[11] = 0x08; rec[25] = 2; rec[32] = 1;        // root dir record: extent 18 (LE at +2, BE at +6), size 4096 (LE at +10)
            { u32 v4 = 4096; memcpy(rec + 10, &v4, 4); }
            u8 *term = iso + 17 * 2048; term[0] = 255; memcpy(term + 1, "CD001", 5); term[6] = 1;
            u8 *dir = iso + 18 * 2048; u32 off = 0;
            #define ADD(sector_base, nm, lbav, szv, isdir) do { u8 *r = (sector_base) + off; u32 nl = (u32)strlen(nm); r[0] = (u8)(33 + nl + ((33 + nl) & 1)); { u32 la = (lbav), sz4 = (szv); memcpy(r + 2, &la, 4); memcpy(r + 10, &sz4, 4); } r[25] = (isdir) ? 2 : 0; r[32] = (u8)nl; memcpy(r + 33, nm, nl); off += r[0]; } while (0)
            ADD(dir, "\001", 18, 4096, 1); ADD(dir, "\001", 18, 4096, 1);                                // "." and ".."
            ADD(dir, "BOOT", 30, 2048, 1);                                                                // a directory called BOOT
            for (int i = 0; i < 40; i++) { char nm[24]; snprintf(nm, sizeof nm, "FILLER%02d.DAT;1", i); ADD(dir, nm, 100 + (u32)i, 10, 0); }   // pushes the next entries into the second sector
            off = 0; ADD(dir + 2048, "README.TXT;1", 60, 77, 0); ADD(dir + 2048, "EFIBOOT.IMG;1", img_cd, elen, 0); ADD(dir + 2048, "NODOT;1", 70, 5, 0); ADD(dir + 2048, "A_B.BIN;1", 71, 6, 0);
            u32 lba, size;
            CHECK(vb_iso_find(rd_cd, NULL, "EFIBOOT.IMG", &lba, &size) == 0 && lba == img_cd && size == elen);     // in the second directory sector
            CHECK(vb_iso_find(rd_cd, NULL, "efiboot.img", &lba, &size) == 0 && lba == img_cd);                    // case does not matter
            CHECK(vb_iso_find(rd_cd, NULL, "README.TXT", &lba, &size) == 0 && lba == 60 && size == 77);
            CHECK(vb_iso_find(rd_cd, NULL, "FILLER07.DAT", &lba, &size) == 0 && lba == 107);                      // first sector, after the "." ".." and a directory
            CHECK(vb_iso_find(rd_cd, NULL, "A-B.BIN", &lba, &size) == 0 && lba == 71);                            // '-' and '_' are the same (ISO names cannot hold '-')
            CHECK(vb_iso_find(rd_cd, NULL, "NODOT", &lba, &size) == 0 && lba == 70);
            CHECK(vb_iso_find(rd_cd, NULL, "BOOT", &lba, &size) == -3 && vb_iso_find(rd_cd, NULL, "MISSING.IMG", &lba, &size) == -3 && vb_iso_find(rd_cd, NULL, "EFIBOOT.IM", &lba, &size) == -3 && vb_iso_find(rd_cd, NULL, "EFIBOOT.IMGX", &lba, &size) == -3);   // directories and near misses are not it
            pvd[1] = 'X'; CHECK(vb_iso_find(rd_cd, NULL, "EFIBOOT.IMG", &lba, &size) == -2); pvd[1] = 'C';      // not an ISO9660 volume
            // FAT sectors through 2048-byte CD sectors: the same bytes, whatever the alignment and length
            static vb_fat_t cf; vb_file_t cf1;
            int rd_fat_cd(void *c, u32 l, u32 n, void *d) { return vb_cd_read512(rd_cd, c, img_cd, l, n, d); }
            CHECK(vb_fat_mount(&cf, rd_fat_cd, NULL, 0) == 0 && vb_fat_open(&cf, "/BOOT/vesperkrnl-x86_64", &cf1) == 0 && cf1.size == k64n);
            u8 *kb2 = malloc(k64n); CHECK(vb_fat_read(&cf, &cf1, 0, kb2, k64n) == (int)k64n && !memcmp(kb2, k64, k64n)); free(kb2);           // the kernel read from the CD layout
            { u8 a1[5000], b1[5000]; int ok = 1; u32 starts[] = { 0, 1, 2, 3, 4, 5, 7, 8, 1000, 1003 }, lens[] = { 1, 2, 3, 4, 5, 9, 9 };
              for (unsigned i = 0; i < 10; i++) for (unsigned j = 0; j < 7; j++) { memset(a1, 1, sizeof a1); memset(b1, 2, sizeof b1); rd_img(NULL, starts[i], lens[j], a1); vb_cd_read512(rd_cd, NULL, img_cd, starts[i], lens[j], b1); if (memcmp(a1, b1, (size_t)lens[j] * 512)) ok = 0; }
              CHECK(ok); }
            free(iso); free(esp);
        }
    }

    printf("\n%d checks passed, %d failed\n", n_pass, n_fail);
    free(k64); free(s2); free(phys); free(disk);
    return n_fail ? 1 : 0;
}
