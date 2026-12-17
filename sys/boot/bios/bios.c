// SPDX-License-Identifier: BSD-3-Clause
// VesperBoot for BIOS machines (MBR): stage 2 main. Protected mode with flat segments, BIOS services through bios_call().
// 0x08000 stage 2 image   0x60000 stack top 0x70000   0x70000 disk bounce buffer (32 KiB)   0x78000 multiboot2 info
// 0x7E000 VBE info blocks   0x7F000 E820 entry
#include "../common/vb.h"
#include "../../include/io.h"

typedef struct { u32 eax, ebx, ecx, edx, esi, edi, ebp; u16 ds, es; u32 flags; } __attribute__((packed)) regs_t;
extern void bios_call(int intno, regs_t *r);
extern void vb_jump(u32 entry, u32 info) __attribute__((noreturn));

#define BOUNCE   ((u8 *)0x70000)
#define BOUNCE_SECTORS 64
#define MB2_BUF  ((void *)0x78000)
#define MB2_CAP  0x6000u
#define VBE_INFO ((u8 *)0x7E000)
#define VBE_MODE ((u8 *)0x7E200)
#define E820_BUF ((u8 *)0x7F000)
#define CF 1u

static u8 drive;

static void rinit(regs_t *r) { memset(r, 0, sizeof *r); }

// ---- disk: INT 13h extended read, any destination address
static int rd_sectors(void *ctx, u32 lba, u32 n, void *dst) {
    (void)ctx;
    u8 *d = dst;
    while (n) {
        u32 k = n > BOUNCE_SECTORS ? BOUNCE_SECTORS : n;
        u8 *dap = (u8 *)0x7D00;                                  // disk address packet in low memory
        memset(dap, 0, 16);
        dap[0] = 16; dap[2] = (u8)k; dap[3] = 0;
        dap[6] = 0x00; dap[7] = 0x70;                            // segment 0x7000, offset 0 = the bounce buffer
        dap[8] = (u8)lba; dap[9] = (u8)(lba >> 8); dap[10] = (u8)(lba >> 16); dap[11] = (u8)(lba >> 24);
        int ok = 0;
        for (int tries = 0; tries < 3 && !ok; tries++) {
            regs_t r; rinit(&r);
            r.eax = 0x4200; r.edx = drive; r.esi = 0x7D00;
            bios_call(0x13, &r);
            if (!(r.flags & CF)) ok = 1;
            else { regs_t z; rinit(&z); z.eax = 0; z.edx = drive; bios_call(0x13, &z); }   // reset, retry
        }
        if (!ok) return -1;
        memcpy(d, BOUNCE, (size_t)k * 512);
        d += (size_t)k * 512; lba += k; n -= k;
    }
    return 0;
}

// ---- keyboard, timer, reboot
static int bios_getkey(void) {
    regs_t r; rinit(&r);
    r.eax = 0x0100; bios_call(0x16, &r);
    if (r.flags & 0x40) return -1;                               // ZF set: nothing waiting
    rinit(&r); r.eax = 0x0000; bios_call(0x16, &r);
    u8 sc = (u8)(r.eax >> 8), ch = (u8)r.eax;
    if (sc == 0x48 && ch == 0) return VB_K_UP;
    if (sc == 0x50 && ch == 0) return VB_K_DOWN;
    if (sc == 0x47 && ch == 0) return VB_K_HOME;
    if (sc == 0x4F && ch == 0) return VB_K_END;
    if (ch == 13 || ch == 10) return VB_K_ENTER;
    if (ch == 27) return VB_K_ESC;
    if (ch == 8) return VB_K_BS;
    return ch ? ch : -1;
}
static void bios_idle(void) {                                    // INT 15h/86h: wait 10 ms (interrupts run during the call, so the keyboard buffer fills)
    regs_t r; rinit(&r); r.eax = 0x8600; r.ecx = 0; r.edx = 10000; bios_call(0x15, &r);
}
static void bios_reboot(void) {
    for (int i = 0; i < 100000 && (inb(0x64) & 2); i++) ;
    outb(0x64, 0xFE);                                            // keyboard controller reset line
    for (;;) __asm__ volatile ("cli; hlt");
}
static void text_put(int row, int col, char c, u8 attr) { ((volatile u16 *)0xB8000)[row * 80 + col] = (u16)(u8)c | ((u16)attr << 8); }

// ---- VBE linear framebuffer, 32 bits per pixel
static int vbe_setup(vb_plat_t *p, vb_fbinfo_t *fb) {
    static const u16 want[][2] = { { 1024, 768 }, { 800, 600 }, { 1280, 1024 }, { 1280, 800 }, { 1366, 768 }, { 1920, 1080 } };
    memset(VBE_INFO, 0, 512);
    memcpy(VBE_INFO, "VBE2", 4);
    regs_t r; rinit(&r); r.eax = 0x4F00; r.es = 0x7E00; r.edi = 0;
    bios_call(0x10, &r);
    if ((r.eax & 0xFFFF) != 0x004F || memcmp(VBE_INFO, "VESA", 4)) return -1;
    u32 mp = *(u16 *)(VBE_INFO + 14) + ((u32)*(u16 *)(VBE_INFO + 16) << 4);
    u16 modes[256]; int nm = 0;
    for (const u16 *m = (const u16 *)(uptr)mp; nm < 255 && *m != 0xFFFF; m++) modes[nm++] = *m;   // copy now: the next call may overwrite the info block
    for (unsigned w = 0; w < sizeof want / sizeof *want; w++)
        for (int i = 0; i < nm; i++) {
            memset(VBE_MODE, 0, 256);
            rinit(&r); r.eax = 0x4F01; r.ecx = modes[i]; r.es = 0x7E00; r.edi = 0x200;
            bios_call(0x10, &r);
            if ((r.eax & 0xFFFF) != 0x004F) continue;
            u16 attr = *(u16 *)(VBE_MODE + 0), xr = *(u16 *)(VBE_MODE + 18), yr = *(u16 *)(VBE_MODE + 20);
            u8 bpp = VBE_MODE[25], model = VBE_MODE[27];
            if ((attr & 0x91) != 0x91 || xr != want[w][0] || yr != want[w][1] || bpp != 32 || model != 6) continue;   // supported, graphics, linear framebuffer, direct colour
            u32 base = *(u32 *)(VBE_MODE + 40), pitch = *(u16 *)(VBE_MODE + 16);
            u8 rs = VBE_MODE[31], rp = VBE_MODE[32], gs = VBE_MODE[33], gp = VBE_MODE[34], bs = VBE_MODE[35], bp = VBE_MODE[36];
            rinit(&r); r.eax = 0x4F02; r.ebx = (u32)modes[i] | 0x4000;
            bios_call(0x10, &r);
            if ((r.eax & 0xFFFF) != 0x004F) continue;
            p->fb = (u8 *)(uptr)base; p->pitch = pitch; p->w = xr; p->h = yr; p->rpos = rp; p->gpos = gp; p->bpos = bp;
            fb->addr = base; fb->pitch = pitch; fb->w = xr; fb->h = yr; fb->bpp = 32; fb->type = 1;
            fb->rpos = rp; fb->rsize = rs; fb->gpos = gp; fb->gsize = gs; fb->bpos = bp; fb->bsize = bs;
            return 0;
        }
    return -1;
}
static void text_mode(void) { regs_t r; rinit(&r); r.eax = 0x0003; bios_call(0x10, &r); }

// ---- memory map: E820
static int e820(vb_mmap_t *mm, int max) {
    int n = 0;
    regs_t r; rinit(&r);
    do {
        memset(E820_BUF, 0, 32);
        r.eax = 0xE820; r.edx = 0x534D4150; r.ecx = 24; r.es = 0x7F00; r.edi = 0;
        bios_call(0x15, &r);
        if ((r.flags & CF) || r.eax != 0x534D4150) break;
        u64 base = *(u64 *)E820_BUF, len = *(u64 *)(E820_BUF + 8); u32 t = *(u32 *)(E820_BUF + 16);
        if (len && n < max) { mm[n].base = base; mm[n].len = len; mm[n].type = t >= 1 && t <= 5 ? t : 2; n++; }
    } while (r.ebx);
    return n;
}

// ---- the boot partition: first active FAT32 partition in the MBR
static int find_boot_partition(u32 *lba) {
    u8 mbr[512];
    if (rd_sectors(0, 0, 1, mbr) || mbr[510] != 0x55 || mbr[511] != 0xAA) return -1;
    for (int i = 0; i < 4; i++) {
        const u8 *e = mbr + 446 + 16 * i;
        if ((e[0] == 0x80) && (e[4] == 0x0B || e[4] == 0x0C)) { *lba = (u32)e[8] | ((u32)e[9] << 8) | ((u32)e[10] << 16) | ((u32)e[11] << 24); return 0; }
    }
    return -2;
}

// ---- CD: the El Torito drive has 2048-byte sectors. The FAT volume is a file on the ISO (EFIBOOT.IMG); FAT sector n lives in CD sector img + n/4
static u32 cd_img;
static int cd_read2k(void *ctx, u32 lba, u32 n, void *dst) {
    (void)ctx;
    u8 *d = dst;
    while (n) {
        u32 k = n > 16 ? 16 : n;                                  // the 32 KiB bounce buffer
        u8 *dap = (u8 *)0x7D00;
        memset(dap, 0, 16);
        dap[0] = 16; dap[2] = (u8)k;
        dap[6] = 0x00; dap[7] = 0x70;
        dap[8] = (u8)lba; dap[9] = (u8)(lba >> 8); dap[10] = (u8)(lba >> 16); dap[11] = (u8)(lba >> 24);
        int ok = 0;
        for (int tries = 0; tries < 3 && !ok; tries++) {
            regs_t r; rinit(&r); r.eax = 0x4200; r.edx = drive; r.esi = 0x7D00;
            bios_call(0x13, &r);
            if (!(r.flags & CF)) ok = 1;
        }
        if (!ok) return -1;
        memcpy(d, BOUNCE, (size_t)k * 2048);
        d += (size_t)k * 2048; lba += k; n -= k;
    }
    return 0;
}
static int rd_sectors_cd(void *ctx, u32 lba512, u32 n, void *dst) { return vb_cd_read512(cd_read2k, ctx, cd_img, lba512, n, dst); }

static vb_fat_t fat;
static vb_file_t kfile;
static int elf_read(void *ctx, u32 off, void *dst, u32 len) { (void)ctx; return vb_fat_read(&fat, &kfile, off, dst, len) == (int)len ? 0 : -1; }

static void fatal(const vb_plat_t *p, const char *msg) {
    if (p->fb) vb_message(p, msg);
    else { for (const char *s = msg; *s; s++) text_put(24, (int)(s - msg), *s, 0x4F); }
    for (;;) __asm__ volatile ("hlt");
}

void vb_bios_main(u32 boot_drive, u32 media) {
    drive = (u8)boot_drive;
    vb_plat_t plat; memset(&plat, 0, sizeof plat);
    vb_fbinfo_t fbi; memset(&fbi, 0, sizeof fbi);
    plat.getkey = bios_getkey; plat.idle = bios_idle; plat.reboot = bios_reboot; plat.text_put = text_put;
    if (vbe_setup(&plat, &fbi) != 0) text_mode();                // no usable VBE mode: the text menu

    vb_config_t cfg; vb_conf_defaults(&cfg);
    const char *notice = "";
    u32 part;
    if (media == 1) {                                            // booted from the CD: the FAT volume is the image file EFIBOOT.IMG on the ISO
        u32 size;
        if (vb_iso_find(cd_read2k, 0, "EFIBOOT.IMG", &cd_img, &size) != 0) fatal(&plat, "VesperBoot: EFIBOOT.IMG not found on the CD");
        if (vb_fat_mount(&fat, rd_sectors_cd, 0, 0) != 0) fatal(&plat, "VesperBoot: the FAT image on the CD is damaged");
    } else if (find_boot_partition(&part) != 0 || vb_fat_mount(&fat, rd_sectors, 0, part) != 0) fatal(&plat, "VesperBoot: no FAT32 boot partition found (is it the active partition?)");
    static char conf[2048];
    vb_file_t cf;
    if (vb_fat_open(&fat, VB_CONF_PATH, &cf) == 0 && cf.size < sizeof conf) {
        int n = vb_fat_read(&fat, &cf, 0, conf, cf.size);
        if (n > 0) { conf[n] = 0; vb_conf_parse(&cfg, conf); }
    } else notice = "No " VB_CONF_PATH " found: booting the built-in default entry.";

    for (;;) {
        char args[64];
        int sel = vb_menu(&plat, &cfg, args, sizeof args, notice);
        if (sel < 0) plat.reboot();
        if (vb_fat_open(&fat, cfg.e[sel].kernel, &kfile) != 0) { notice = "Cannot find that kernel on the boot partition."; cfg.timeout = -1; cfg.def = sel; continue; }
        vb_elf_src_t src = { elf_read, 0, 0, 0, 0 };
        u32 entry, end;
        int r = vb_elf_load(&src, &entry, &end);
        if (r) { notice = r == VB_E_ELF ? "That file is not a 32/64-bit x86 ELF kernel." : r == VB_E_READ ? "Reading the kernel from the disk failed." : "The kernel segments are outside 1 MiB - 4 GiB."; cfg.timeout = -1; cfg.def = sel; continue; }

        static vb_mmap_t mm[64];
        int nmm = e820(mm, 64);

        // modules (the installer's kernels and loader images): after the kernel, inside memory the BIOS reports as free
        static vb_module_t mods[VB_MAX_MODULES]; int nmods = 0;
        if (cfg.e[sel].modules) {
            u32 base = (end > 0x900000 ? end : 0x900000);
            base = (base + 0xFFF) & ~0xFFFu;
            int bad = 0;
            for (int i = 0; i < cfg.nmods && !bad; i++) {
                vb_file_t mf;
                if (vb_fat_open(&fat, cfg.mod_path[i], &mf) != 0) continue;       // an absent optional file (no i686 kernel built, say) is skipped
                u64 top = (u64)base + mf.size;
                int fits = 0;
                for (int k = 0; k < nmm; k++) if (mm[k].type == 1 && mm[k].base <= base && top <= mm[k].base + mm[k].len) fits = 1;
                if (!fits || top > 0xF0000000ull) { bad = 1; break; }
                if (mf.size && vb_fat_read(&fat, &mf, 0, (void *)(uptr)base, mf.size) != (int)mf.size) { bad = 2; break; }
                mods[nmods].start = base; mods[nmods].end = base + mf.size; k_strcpy(mods[nmods].name, cfg.mod_name[i]); nmods++;
                base = (u32)((top + 0xFFF) & ~0xFFFull);
            }
            if (bad) { notice = bad == 1 ? "Not enough free memory for the installer files." : "Reading an installer file failed."; cfg.timeout = -1; cfg.def = sel; continue; }
        }
        text_mode();                                             // the kernel starts on the VGA text console
        vb_fbinfo_t ega = { 0xB8000, 160, 80, 25, 16, 2, 0, 0, 0, 0, 0, 0 };
        u32 sz = vb_mb2_build(MB2_BUF, MB2_CAP, args, mm, nmm, &ega, 0, mods, nmods);
        if (!sz) { cfg.timeout = -1; notice = "Boot information does not fit."; continue; }
        vb_jump(entry, (u32)(uptr)MB2_BUF);
    }
}
