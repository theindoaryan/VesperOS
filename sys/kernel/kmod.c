// SPDX-License-Identifier: BSD-3-Clause
#include "kmod.h"
#include "string.h"

// ---- ELF64 relocatable object structures (the few we need)
typedef struct { u8 ident[16]; u16 type, machine; u32 version; u64 entry, phoff, shoff; u32 flags; u16 ehsize, phentsize, phnum, shentsize, shnum, shstrndx; } Ehdr;
typedef struct { u32 name, type; u64 flags, addr, offset, size; u32 link, info; u64 addralign, entsize; } Shdr;
typedef struct { u32 name; u8 info, other; u16 shndx; u64 value, size; } Sym;
typedef struct { u64 offset, info; s64 addend; } Rela;
#define SHT_SYMTAB 2
#define SHT_RELA 4
#define SHT_NOBITS 8
#define SHF_ALLOC 2
#define SHN_UNDEF 0
#define SHN_LORESERVE 0xff00
#define SHN_ABS 0xfff1
#define SHN_COMMON 0xfff2
#define R_X86_64_64 1
#define R_X86_64_PC32 2
#define R_X86_64_PLT32 4
#define R_X86_64_32 10
#define R_X86_64_32S 11
#define ELF64_R_SYM(i) ((u32)((i) >> 32))
#define ELF64_R_TYPE(i) ((u32)(i))

static u8 arena[KMOD_ARENA] __attribute__((aligned(4096)));
static u64 arena_used;
static kmod_info_t mods[KMOD_MAX];
static int nmods;
int (*kmod_read_file)(const char *path, char *buf, int max);
static u8 filebuf[KMOD_FILE_MAX];

void kmod_arena_range(void **base, size_t *len) { *base = arena; *len = sizeof arena; }
int kmod_count(void) { return nmods; }
const kmod_info_t *kmod_at(int i) { return (i >= 0 && i < nmods) ? &mods[i] : NULL; }
bool kmod_loaded(const char *name) { for (int i = 0; i < nmods; i++) if (k_streq(mods[i].name, name)) return true; return false; }

static void fail(char *err, size_t n, const char *a, const char *b) {
    size_t o = 0;
    for (; a && a[o] && o + 1 < n; o++) err[o] = a[o];
    for (size_t i = 0; b && b[i] && o + 1 < n; i++) err[o++] = b[i];
    if (n) err[o] = 0;
}
static const void *ksym_find(const char *name) { for (int i = 0; i < ksyms_count; i++) if (k_streq(ksyms[i].name, name)) return ksyms[i].addr; return NULL; }
static bool inrange(u64 off, u64 size, u64 len) { return off <= len && size <= len - off; }

int kmod_load_image(const u8 *img, u32 len, char *err, size_t errsz) {
    const Ehdr *eh = (const Ehdr *)img;
    if (len < sizeof(Ehdr) || img[0] != 0x7F || img[1] != 'E' || img[2] != 'L' || img[3] != 'F') { fail(err, errsz, "not an ELF file", NULL); return -1; }
    if (img[4] != 2 || img[5] != 1 || eh->machine != 62) { fail(err, errsz, "not an x86_64 little-endian ELF64 object", NULL); return -1; }
    if (eh->type != 1) { fail(err, errsz, "not a relocatable object (build the module with gcc -c)", NULL); return -1; }
    if (eh->shentsize != sizeof(Shdr) || eh->shnum == 0 || eh->shnum > 64 || !inrange(eh->shoff, (u64)eh->shnum * sizeof(Shdr), len)) { fail(err, errsz, "bad section table", NULL); return -1; }
    if (nmods >= KMOD_MAX) { fail(err, errsz, "too many modules loaded", NULL); return -1; }
    const Shdr *sh = (const Shdr *)(img + eh->shoff);
    int n = eh->shnum;
    // 1. lay out the allocatable sections in the arena
    static u64 base[64]; u64 start = (arena_used + 63) & ~63ull, pos = start;
    for (int i = 0; i < n; i++) {
        base[i] = 0;
        if (!(sh[i].flags & SHF_ALLOC) || sh[i].size == 0) continue;
        u64 al = sh[i].addralign ? sh[i].addralign : 1;
        if (al > 4096 || (al & (al - 1))) { fail(err, errsz, "bad section alignment", NULL); return -1; }
        pos = (pos + al - 1) & ~(al - 1);
        if (sh[i].type != SHT_NOBITS && !inrange(sh[i].offset, sh[i].size, len)) { fail(err, errsz, "section outside the file", NULL); return -1; }
        if (pos + sh[i].size > sizeof arena) { fail(err, errsz, "out of module memory (256 KiB for all modules)", NULL); return -1; }
        base[i] = (u64)(uptr)&arena[pos];
        pos += sh[i].size;
    }
    // find the symbol table
    int symi = -1;
    for (int i = 0; i < n; i++) if (sh[i].type == SHT_SYMTAB) symi = i;
    if (symi < 0 || sh[symi].entsize != sizeof(Sym) || !inrange(sh[symi].offset, sh[symi].size, len) || sh[symi].link >= (u32)n) { fail(err, errsz, "no symbol table", NULL); return -1; }
    const Sym *sym = (const Sym *)(img + sh[symi].offset); u32 nsym = (u32)(sh[symi].size / sizeof(Sym));
    const Shdr *strsh = &sh[sh[symi].link]; if (!inrange(strsh->offset, strsh->size, len)) { fail(err, errsz, "bad string table", NULL); return -1; }
    const char *strtab = (const char *)(img + strsh->offset);
    // 2. common symbols get space after the sections
    static u64 common_addr[512];
    if (nsym > 512) { fail(err, errsz, "too many symbols", NULL); return -1; }
    for (u32 s = 0; s < nsym; s++) {
        common_addr[s] = 0;
        if (sym[s].shndx != SHN_COMMON) continue;
        u64 al = sym[s].value ? sym[s].value : 1; pos = (pos + al - 1) & ~(al - 1);
        if (pos + sym[s].size > sizeof arena) { fail(err, errsz, "out of module memory", NULL); return -1; }
        common_addr[s] = (u64)(uptr)&arena[pos]; pos += sym[s].size;
    }
    // 3. copy section contents
    for (int i = 0; i < n; i++) {
        if (!base[i]) continue;
        if (sh[i].type == SHT_NOBITS) k_memset((void *)(uptr)base[i], 0, sh[i].size); else k_memcpy((void *)(uptr)base[i], img + sh[i].offset, sh[i].size);
    }
    // 4. resolve symbols
    static u64 symaddr[512]; int resolved = 0;
    for (u32 s = 0; s < nsym; s++) {
        const char *nm = strtab + sym[s].name;
        if (sym[s].name >= strsh->size) { fail(err, errsz, "bad symbol name", NULL); return -1; }
        if (sym[s].shndx == SHN_UNDEF) {
            if (s == 0 || !nm[0]) { symaddr[s] = 0; continue; }
            const void *a = ksym_find(nm);
            if (!a) { fail(err, errsz, "unresolved symbol (not exported by the kernel): ", nm); return -1; }
            symaddr[s] = (u64)(uptr)a; resolved++;
        } else if (sym[s].shndx == SHN_ABS) symaddr[s] = sym[s].value;
        else if (sym[s].shndx == SHN_COMMON) symaddr[s] = common_addr[s];
        else if (sym[s].shndx < n) symaddr[s] = base[sym[s].shndx] + sym[s].value;
        else symaddr[s] = 0;
    }
    // 5. relocations
    for (int i = 0; i < n; i++) {
        if (sh[i].type != SHT_RELA) continue;
        u32 target = sh[i].info; if (target >= (u32)n || !base[target]) continue;       // relocations of sections that are not loaded (debug info)
        if (!inrange(sh[i].offset, sh[i].size, len)) { fail(err, errsz, "relocation table outside the file", NULL); return -1; }
        const Rela *r = (const Rela *)(img + sh[i].offset); u32 nr = (u32)(sh[i].size / sizeof(Rela));
        for (u32 k = 0; k < nr; k++) {
            u32 si = ELF64_R_SYM(r[k].info), type = ELF64_R_TYPE(r[k].info);
            if (si >= nsym || r[k].offset + 8 > sh[target].size) { fail(err, errsz, "bad relocation", NULL); return -1; }
            u64 P = base[target] + r[k].offset; s64 val = (s64)symaddr[si] + r[k].addend;
            switch (type) {
            case R_X86_64_64: { u64 v = (u64)val; k_memcpy((void *)(uptr)P, &v, 8); break; }
            case R_X86_64_PC32: case R_X86_64_PLT32: { s64 d = val - (s64)P; if (d != (s32)d) { fail(err, errsz, "relocation out of range (module placed too far from the kernel)", NULL); return -1; } s32 v = (s32)d; k_memcpy((void *)(uptr)P, &v, 4); break; }
            case R_X86_64_32: { if ((u64)val != (u32)val) { fail(err, errsz, "32-bit relocation out of range", NULL); return -1; } u32 v = (u32)val; k_memcpy((void *)(uptr)P, &v, 4); break; }
            case R_X86_64_32S: { if (val != (s32)val) { fail(err, errsz, "32-bit relocation out of range", NULL); return -1; } s32 v = (s32)val; k_memcpy((void *)(uptr)P, &v, 4); break; }
            default: fail(err, errsz, "unsupported relocation type (build with -fno-pic -mcmodel=small)", NULL); return -1;
            }
        }
    }
    // 6. the module's own symbols
    const char *name = NULL, *desc = ""; int (*init)(void) = NULL; void (*exitf)(void) = NULL; int abi = 0;
    for (u32 s = 0; s < nsym; s++) {
        if (sym[s].shndx == SHN_UNDEF || sym[s].shndx >= SHN_LORESERVE) continue;
        const char *nm = strtab + sym[s].name;
        if (k_streq(nm, "kmod_name")) name = (const char *)(uptr)symaddr[s];
        else if (k_streq(nm, "kmod_desc")) desc = (const char *)(uptr)symaddr[s];
        else if (k_streq(nm, "kmod_abi")) abi = *(const int *)(uptr)symaddr[s];
        else if (k_streq(nm, "kmod_init")) init = (int (*)(void))(uptr)symaddr[s];
        else if (k_streq(nm, "kmod_exit")) exitf = (void (*)(void))(uptr)symaddr[s];
    }
    if (!name || !init) { fail(err, errsz, "the module defines no kmod_name / kmod_init", NULL); return -1; }
    if (abi != KMOD_ABI) { fail(err, errsz, "wrong module ABI version (rebuild the module against this kernel)", NULL); return -1; }
    if (k_strlen(name) >= sizeof mods[0].name) { fail(err, errsz, "module name too long", NULL); return -1; }
    if (kmod_loaded(name)) { fail(err, errsz, "already loaded: ", name); return -1; }
    // 7. go
    kmod_info_t *m = &mods[nmods];
    k_memset(m, 0, sizeof *m);
    k_strcpy(m->name, name); { size_t dl = k_strlen(desc); if (dl >= sizeof m->desc) dl = sizeof m->desc - 1; k_memcpy(m->desc, desc, dl); }
    m->base = start; m->size = pos - start; m->exit = exitf; m->nsyms_resolved = resolved;
    arena_used = pos; nmods++;
    int r = init();
    if (r != 0) { nmods--; arena_used = start; fail(err, errsz, "the module's init function failed", NULL); return -2; }
    return 0;
}

int kmod_load_name(const char *name, char *err, size_t errsz) {
    char path[96];
    if (!kmod_read_file) { fail(err, errsz, "no storage", NULL); return -1; }
    if (!name[0] || k_strlen(name) > 40) { fail(err, errsz, "bad module name", NULL); return -1; }
    for (const char *p = name; *p; p++) if (*p == '/' || *p == '.') { fail(err, errsz, "give a module name, not a path", NULL); return -1; }
    k_strcpy(path, KMOD_DIR "/"); k_strcat(path, name); k_strcat(path, ".ko");
    int n = kmod_read_file(path, (char *)filebuf, (int)sizeof filebuf);
    if (n < 0) { fail(err, errsz, "cannot read ", path); return -1; }
    return kmod_load_image(filebuf, (u32)n, err, errsz);
}

int kmod_unload(const char *name, char *err, size_t errsz) {
    for (int i = 0; i < nmods; i++) {
        if (!k_streq(mods[i].name, name)) continue;
        if (!mods[i].exit) { fail(err, errsz, "this module has no kmod_exit: it cannot be unloaded", NULL); return -1; }
        if (i != nmods - 1) { fail(err, errsz, "unload the modules loaded after it first (the memory is released in reverse order)", NULL); return -1; }
        mods[i].exit();
        arena_used = mods[i].base;
        nmods--;
        return 0;
    }
    fail(err, errsz, "not loaded: ", name);
    return -1;
}
