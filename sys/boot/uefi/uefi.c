// SPDX-License-Identifier: BSD-3-Clause
// VesperBoot for UEFI machines: \EFI\BOOT\BOOTX64.EFI. Same menu, config and kernels as the BIOS loader, files come from the
// firmware's SimpleFileSystem on the ESP, the screen from GOP. After ExitBootServices a small trampoline goes from long mode
// to the 32-bit protected-mode entry the multiboot2 kernels expect.
#include "efi.h"
#include "../common/vb.h"

static EFI_SYSTEM_TABLE *ST;
static EFI_BOOT_SERVICES *BS;
static EFI_HANDLE IMG;

static const EFI_GUID gop_guid = { 0x9042a9de, 0x23dc, 0x4a38, { 0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a } };
static const EFI_GUID li_guid  = { 0x5b1b31a1, 0x9562, 0x11d2, { 0x8e, 0x3f, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };
static const EFI_GUID sfs_guid = { 0x964e5b22, 0x6459, 0x11d2, { 0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };

extern u8 tramp_start[], tramp_end[], tramp_gdtr[], tramp_entry[], tramp_info[], tramp_nseg[], tramp_segs[];

// ---- console / keyboard
static int ms_idle;
static int uefi_getkey(void) {
    EFI_INPUT_KEY k;
    if (ST->ConIn->ReadKeyStroke(ST->ConIn, &k) != EFI_SUCCESS) return -1;
    switch (k.ScanCode) { case 1: return VB_K_UP; case 2: return VB_K_DOWN; case 5: return VB_K_HOME; case 6: return VB_K_END; case 0x17: return VB_K_ESC; }
    if (k.UnicodeChar == 13) return VB_K_ENTER;
    if (k.UnicodeChar == 8) return VB_K_BS;
    return k.UnicodeChar && k.UnicodeChar < 127 ? k.UnicodeChar : -1;
}
static void uefi_idle(void) { BS->Stall(10000); ms_idle += 10; }
static void uefi_reboot(void) { ST->RuntimeServices->ResetSystem(0, 0, 0, 0); for (;;) ; }
static void text_put(int row, int col, char c, u8 attr) {
    CHAR16 s[2] = { (CHAR16)(u8)c, 0 };
    ST->ConOut->SetAttribute(ST->ConOut, (UINTN)((attr & 0x0F) | ((attr >> 4) & 0x07) << 4));
    ST->ConOut->SetCursorPosition(ST->ConOut, (UINTN)col, (UINTN)row);
    ST->ConOut->OutputString(ST->ConOut, s);
}

// ---- graphics output: 1024x768 if the firmware has it, else what it is already in (when big enough)
static int gop_setup(vb_plat_t *p, vb_fbinfo_t *fb) {
    EFI_GOP *g;
    if (BS->LocateProtocol(&gop_guid, 0, (void **)&g) != EFI_SUCCESS || !g->Mode) return -1;
    u32 best = 0xFFFFFFFFu;
    for (u32 i = 0; i < g->Mode->MaxMode; i++) {
        UINTN sz; EFI_GOP_MODE_INFO *mi;
        if (g->QueryMode(g, i, &sz, &mi) != EFI_SUCCESS) continue;
        if (mi->HRes == 1024 && mi->VRes == 768 && mi->PixelFormat <= 1) { best = i; break; }
    }
    if (best != 0xFFFFFFFFu && best != g->Mode->Mode) g->SetMode(g, best);
    EFI_GOP_MODE_INFO *i = g->Mode->Info;
    if (!i || i->PixelFormat > 2 || i->HRes < 800 || i->VRes < 600) return -1;
    u8 rp, gp, bp;
    if (i->PixelFormat == 0) { rp = 0; gp = 8; bp = 16; }
    else if (i->PixelFormat == 1) { rp = 16; gp = 8; bp = 0; }
    else {                                                        // bitmask: only plain 8-bit channels
        u32 m[3] = { i->R, i->G, i->B }; u8 pos[3];
        for (int k = 0; k < 3; k++) { if (!m[k]) return -1; u8 s = 0; while (!((m[k] >> s) & 1)) s++; pos[k] = s; if (((m[k] >> s) & 0xFF) != 0xFF) return -1; }
        rp = pos[0]; gp = pos[1]; bp = pos[2];
    }
    p->fb = (u8 *)(uptr)g->Mode->FrameBufferBase; p->pitch = i->PixelsPerScanLine * 4; p->w = i->HRes; p->h = i->VRes;
    p->rpos = rp; p->gpos = gp; p->bpos = bp;
    fb->addr = g->Mode->FrameBufferBase; fb->pitch = p->pitch; fb->w = i->HRes; fb->h = i->VRes; fb->bpp = 32; fb->type = 1;
    fb->rpos = rp; fb->rsize = 8; fb->gpos = gp; fb->gsize = 8; fb->bpos = bp; fb->bsize = 8;
    return 0;
}

// ---- files
static EFI_FILE *root;
static EFI_FILE *kfile;
static void to16(const char *s, CHAR16 *o) { for (; *s; s++) *o++ = *s == '/' ? '\\' : (CHAR16)(u8)*s; *o = 0; }
static EFI_STATUS open_file(const char *path, EFI_FILE **f) { CHAR16 n[130]; to16(path, n); return root->Open(root, f, n, 1, 0); }

static int elf_read(void *ctx, u32 off, void *dst, u32 len) {
    (void)ctx;
    if (kfile->SetPosition(kfile, off) != EFI_SUCCESS) return -1;
    UINTN n = len;
    return kfile->Read(kfile, &n, dst) == EFI_SUCCESS && n == len ? 0 : -1;
}
// the kernel is NOT loaded where it will run. Its segments go to scratch memory (any free pages), and the trampoline copies them to
// their final addresses once boot services are gone. Asking the firmware for the final range up front (AllocateAddress) fails
// whenever it owns a page in there, and the kernel's range is 1 MiB .. ~8 MiB (the .bss alone is 7 MiB). This is what GRUB does too.
typedef struct { u64 pa, fsz, msz; u64 tmp; u64 tmp_pages; } seg_t;
static seg_t segs[8];
static int nseg;

static u64 pages_of(u64 bytes) { return (bytes + 0xFFF) >> 12; }
static int elf_claim(void *ctx, u64 pa, u64 fsz, u64 msz) {
    (void)ctx;
    if (nseg >= 8) return -1;
    seg_t *g = &segs[nseg];
    g->pa = pa; g->fsz = fsz; g->msz = msz; g->tmp_pages = pages_of(fsz ? fsz : 1);
    g->tmp = 0;
    if (BS->AllocatePages(AllocateAnyPages, EfiLoaderData, g->tmp_pages, &g->tmp) != EFI_SUCCESS) return -1;
    nseg++;
    return 0;
}
static void *elf_map(void *ctx, u64 pa) {
    (void)ctx;
    for (int i = 0; i < nseg; i++) if (segs[i].pa == pa) return (void *)(uptr)segs[i].tmp;
    return 0;
}

// pages that must stay out of [lo,hi): the trampoline, the boot information and the scratch copies of the kernel
static int overlaps(u64 a, u64 apages, u64 lo, u64 hi) { return a < hi && a + (apages << 12) > lo; }
static int alloc_outside(u32 type, u32 memtype, u64 pages, u64 lo, u64 hi, u64 *out) {
    u64 rejected[24]; u64 rpages = pages; int nrej = 0, ok = 0;
    for (int tries = 0; tries < 24; tries++) {
        u64 a = 0xFFFFFFFFull;
        if (BS->AllocatePages(type, memtype, pages, &a) != EFI_SUCCESS) break;
        if (!overlaps(a, pages, lo, hi)) { *out = a; ok = 1; break; }
        rejected[nrej++] = a;                                        // keep it allocated so the next try gets different pages
    }
    for (int i = 0; i < nrej; i++) BS->FreePages(rejected[i], rpages);
    return ok ? 0 : -1;
}

static void hex(char *o, u64 v) {
    static const char d[] = "0123456789abcdef";
    int n = 0; char t[17];
    do { t[n++] = d[v & 15]; v >>= 4; } while (v && n < 16);
    *o++ = '0'; *o++ = 'x';
    while (n) *o++ = t[--n];
    *o = 0;
}

// is every page of [lo,hi) memory the kernel may overwrite once boot services are gone? returns 0, else the bad address and type
static int range_usable(const u8 *map, UINTN msz, UINTN dsz, u64 lo, u64 hi, u64 *bad, u32 *badtype) {
    u64 cur = lo;
    while (cur < hi) {
        const EFI_MEMORY_DESCRIPTOR *hit = 0;
        for (UINTN o = 0; o + dsz <= msz; o += dsz) {
            const EFI_MEMORY_DESCRIPTOR *d = (const EFI_MEMORY_DESCRIPTOR *)(map + o);
            if (cur >= d->PhysicalStart && cur < d->PhysicalStart + (d->NumberOfPages << 12)) { hit = d; break; }
        }
        if (!hit) { *bad = cur; *badtype = 0xFFFF; return -1; }
        u32 t = hit->Type;
        if (!(t == 1 || t == 2 || t == 3 || t == 4 || t == 7)) { *bad = cur; *badtype = t; return -1; }   // loader/boot services code+data, conventional
        cur = hit->PhysicalStart + (hit->NumberOfPages << 12);
    }
    return 0;
}

static void put_msg(vb_plat_t *p, const char *m) { vb_message(p, m); }

static int mb2_type(u32 t) {
    switch (t) {
        case 1: case 2: case 3: case 4: case 7: return 1;         // loader and boot-services memory, conventional: usable once boot services are gone
        case 9: return 3;                                         // ACPI reclaimable
        case 10: return 4;                                        // ACPI NVS
        case 8: return 5;                                         // unusable
        default: return 2;
    }
}

EFI_STATUS efi_main(EFI_HANDLE image, EFI_SYSTEM_TABLE *st) {
    IMG = image; ST = st; BS = st->BootServices;
    BS->SetWatchdogTimer(0, 0, 0, 0);
    vb_plat_t plat; memset(&plat, 0, sizeof plat);
    vb_fbinfo_t fbi; memset(&fbi, 0, sizeof fbi);
    plat.getkey = uefi_getkey; plat.idle = uefi_idle; plat.reboot = uefi_reboot; plat.text_put = text_put;
    if (gop_setup(&plat, &fbi) != 0) { st->ConOut->ClearScreen(st->ConOut); st->ConOut->EnableCursor(st->ConOut, 0); }

    EFI_LOADED_IMAGE *li; EFI_SFS *sfs;
    if (BS->HandleProtocol(image, &li_guid, (void **)&li) != EFI_SUCCESS || BS->HandleProtocol(li->DeviceHandle, &sfs_guid, (void **)&sfs) != EFI_SUCCESS || sfs->OpenVolume(sfs, &root) != EFI_SUCCESS) {
        put_msg(&plat, "VesperBoot: cannot open the boot partition"); for (;;) BS->Stall(1000000);
    }
    vb_config_t cfg; vb_conf_defaults(&cfg);
    const char *notice = "";
    static char conf[2048];
    EFI_FILE *cf;
    if (open_file(VB_CONF_PATH, &cf) == EFI_SUCCESS) {
        UINTN n = sizeof conf - 1;
        if (cf->Read(cf, &n, conf) == EFI_SUCCESS && n > 0) { conf[n] = 0; vb_conf_parse(&cfg, conf); }
        cf->Close(cf);
    } else notice = "No " VB_CONF_PATH " found: booting the built-in default entry.";

    for (;;) {
        char args[64];
        int sel = vb_menu(&plat, &cfg, args, sizeof args, notice);
        if (sel < 0) uefi_reboot();
        if (open_file(cfg.e[sel].kernel, &kfile) != EFI_SUCCESS) { notice = "Cannot find that kernel on the boot partition."; cfg.timeout = -1; cfg.def = sel; continue; }
        nseg = 0;
        vb_elf_src_t src = { elf_read, elf_claim, 0, elf_map, 1 };
        u32 entry, end;
        int r = vb_elf_load(&src, &entry, &end);
        kfile->Close(kfile);
        if (r) {
            notice = r == VB_E_ELF ? "That file is not a 32/64-bit x86 ELF kernel." : r == VB_E_READ ? "Reading the kernel from the disk failed."
                   : r == VB_E_ADDR ? "The kernel's segments are outside 1 MiB - 4 GiB." : "Not enough memory for the kernel.";
            cfg.timeout = -1; cfg.def = sel; continue;
        }
        u64 lo = ~0ull, hi = 0;
        for (int i = 0; i < nseg; i++) { if (segs[i].pa < lo) lo = segs[i].pa; if (segs[i].pa + segs[i].msz > hi) hi = segs[i].pa + segs[i].msz; }
        lo &= ~0xFFFull; hi = (hi + 0xFFF) & ~0xFFFull;

        // the boot information and the trampoline below 4 GiB, all of it outside the kernel's final range
        u64 info_pa = 0, tramp_pa = 0;
        if (alloc_outside(AllocateMaxAddress, EfiLoaderData, 8, lo, hi, &info_pa) || alloc_outside(AllocateMaxAddress, EfiLoaderCode, 1, lo, hi, &tramp_pa)) {
            notice = "Out of memory below 4 GiB."; cfg.timeout = -1; continue;
        }
        // modules: the installer's kernels and loader images. Below 4 GiB, outside the kernel's final range, absent optional files skipped
        static vb_module_t mods[VB_MAX_MODULES]; int nmods = 0, modfail = 0;
        if (cfg.e[sel].modules) {
            for (int i = 0; i < cfg.nmods && !modfail; i++) {
                EFI_FILE *mf;
                if (open_file(cfg.mod_path[i], &mf) != EFI_SUCCESS) continue;
                u64 size = 0;
                if (mf->SetPosition(mf, ~0ull) != EFI_SUCCESS || mf->GetPosition(mf, &size) != EFI_SUCCESS || mf->SetPosition(mf, 0) != EFI_SUCCESS) { modfail = 2; mf->Close(mf); break; }
                u64 pages = pages_of(size ? size : 1), addr = 0;
                if (alloc_outside(AllocateMaxAddress, EfiLoaderData, pages, lo, hi, &addr)) { modfail = 1; mf->Close(mf); break; }
                UINTN n = (UINTN)size;
                if (size && (mf->Read(mf, &n, (void *)(uptr)addr) != EFI_SUCCESS || n != size)) { modfail = 2; mf->Close(mf); break; }
                mf->Close(mf);
                mods[nmods].start = (u32)addr; mods[nmods].end = (u32)(addr + size); k_strcpy(mods[nmods].name, cfg.mod_name[i]); nmods++;
            }
            if (modfail) { notice = modfail == 1 ? "Not enough memory below 4 GiB for the installer files." : "Reading an installer file failed."; cfg.timeout = -1; cfg.def = sel; continue; }
        }
        int moved_ok = 1;
        for (int i = 0; i < nseg && moved_ok; i++) {                 // a scratch copy that sits inside the final range would be overwritten by the copy: move it
            if (!overlaps(segs[i].tmp, segs[i].tmp_pages, lo, hi)) continue;
            u64 n = 0;
            if (alloc_outside(AllocateAnyPages, EfiLoaderData, segs[i].tmp_pages, lo, hi, &n)) { moved_ok = 0; break; }
            memcpy((void *)(uptr)n, (void *)(uptr)segs[i].tmp, (size_t)segs[i].fsz);
            BS->FreePages(segs[i].tmp, segs[i].tmp_pages);
            segs[i].tmp = n;
        }
        if (!moved_ok) { notice = "Out of memory for the kernel."; cfg.timeout = -1; continue; }
        static u8 mapbuf[65536];
        UINTN msz, key, dsz; u32 dver;
        for (int tries = 0; tries < 4; tries++) {
            msz = sizeof mapbuf;
            if (BS->GetMemoryMap(&msz, (EFI_MEMORY_DESCRIPTOR *)mapbuf, &key, &dsz, &dver) != EFI_SUCCESS) break;
            u64 bad; u32 btype;
            if (range_usable(mapbuf, msz, dsz, lo, hi, &bad, &btype)) {   // the firmware keeps memory inside the kernel's range: say where, do not guess
                static char em[96]; char a[24], b[24], c[24];
                hex(a, lo); hex(b, hi); hex(c, bad);
                k_strcpy(em, "Kernel range "); k_strcat(em, a); k_strcat(em, "-"); k_strcat(em, b); k_strcat(em, " not free at "); k_strcat(em, c);
                k_strcat(em, btype == 0xFFFF ? " (no RAM)" : " (firmware memory type "); if (btype != 0xFFFF) { char t[12]; k_itoa(btype, t, 10); k_strcat(em, t); k_strcat(em, ")"); }
                notice = em; cfg.timeout = -1; cfg.def = sel; goto retry_menu;
            }
            if (BS->ExitBootServices(image, key) == EFI_SUCCESS) goto exited;
        }
        notice = "ExitBootServices failed."; cfg.timeout = -1; continue;
retry_menu:
        continue;
exited:;
        static vb_mmap_t mm[256];
        int nmm = 0;
        for (UINTN o = 0; o + dsz <= msz; o += dsz) {
            const EFI_MEMORY_DESCRIPTOR *d = (const EFI_MEMORY_DESCRIPTOR *)(mapbuf + o);
            u32 t = (u32)mb2_type(d->Type); u64 len = d->NumberOfPages << 12;
            if (nmm && mm[nmm - 1].type == t && mm[nmm - 1].base + mm[nmm - 1].len == d->PhysicalStart) mm[nmm - 1].len += len;   // merge neighbours
            else if (nmm < 256) { mm[nmm].base = d->PhysicalStart; mm[nmm].len = len; mm[nmm].type = t; nmm++; }
        }
        u32 sz = vb_mb2_build((void *)(uptr)info_pa, 8 * 4096, args, mm, nmm, plat.fb ? &fbi : 0, (u64)(uptr)ST, mods, nmods);
        (void)sz;
        u32 off_gdtr = (u32)(tramp_gdtr - tramp_start), off_entry = (u32)(tramp_entry - tramp_start), off_info = (u32)(tramp_info - tramp_start);
        memcpy((void *)(uptr)tramp_pa, tramp_start, (size_t)(tramp_end - tramp_start));
        u8 *t = (u8 *)(uptr)tramp_pa;
        *(u64 *)(t + off_gdtr + 2) = tramp_pa + (u64)(off_gdtr - 24);       // tramp_gdt sits 24 bytes before tramp_gdtr
        *(u32 *)(t + off_entry) = entry;
        *(u32 *)(t + off_info) = (u32)info_pa;
        *(u32 *)(t + (tramp_nseg - tramp_start)) = (u32)nseg;                 // what the trampoline copies to where
        u64 *tab = (u64 *)(t + (tramp_segs - tramp_start));
        for (int i = 0; i < nseg; i++) { tab[4 * i] = segs[i].tmp; tab[4 * i + 1] = segs[i].pa; tab[4 * i + 2] = segs[i].fsz; tab[4 * i + 3] = segs[i].msz; }
        ((void (*)(void))(uptr)tramp_pa)();
        for (;;) __asm__ volatile ("hlt");
    }
}
