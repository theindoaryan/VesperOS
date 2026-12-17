// SPDX-License-Identifier: BSD-3-Clause
// 64-bit only: paging and 64-bit arithmetic, and the 32-bit kernel has no libgcc for the latter
#if defined(__x86_64__)
#include "uexec.h"
#include "pmm.h"
#include "string.h"

static u16 g16(const u8 *p) { return (u16)(p[0] | (p[1] << 8)); }
static u32 g32(const u8 *p) { return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24); }
static u64 g64(const u8 *p) { return (u64)g32(p) | ((u64)g32(p + 4) << 32); }

const char *uexec_strerror(int e) {
    switch (e) {
        case UE_NOEXEC:  return "not an executable (no ELF header)";
        case UE_ARCH:    return "not a 64-bit x86_64 ELF executable";
        case UE_RANGE:   return "needs the Ring 3 environment (boot entry Ring 3 init and login); the kernel shell runs only programs linked above 512 GiB (static-pie or 0x8000400000)";
        case UE_MEM:     return "out of memory";
        case UE_BAD:     return "damaged ELF headers";
        case UE_DYNAMIC: return "needs a dynamic linker (static binaries only for now)";
    }
    return "failed";
}

static u64 rnd(u64 *s) { u64 x = *s ? *s : 0x9E3779B97F4A7C15ull; x ^= x << 13; x ^= x >> 7; x ^= x << 17; return *s = x; }

#define ALIGN_UP(x, a) (((x) + (a) - 1) & ~((u64)(a) - 1))

int uexec_load(uproc_t *p, const u8 *elf, u32 len, const char *const *argv, const char *const *envp, u32 uid, u32 gid, u64 seed) {
    k_memset(p, 0, sizeof *p);
    if (len < 64 || elf[0] != 0x7F || elf[1] != 'E' || elf[2] != 'L' || elf[3] != 'F') return UE_NOEXEC;
    if (elf[4] != 2 || elf[5] != 1 || g16(elf + 18) != 62) return UE_ARCH;
    u16 type = g16(elf + 16);
    if (type != 2 && type != 3) return UE_ARCH;
    u64 entry = g64(elf + 24), phoff = g64(elf + 32); u32 phentsz = g16(elf + 54), phnum = g16(elf + 56);
    if (phentsz < 56 || phnum == 0 || phnum > 16 || phoff + (u64)phnum * phentsz > len) return UE_BAD;

    // pass 1: checks, the address range and the dynamic-linker test
    u64 lo = ~0ull, hi = 0, total = 0;
    for (u32 i = 0; i < phnum; i++) {
        const u8 *ph = elf + phoff + (u64)i * phentsz;
        u32 pt = g32(ph);
        if (pt == 3) return UE_DYNAMIC;                                   // PT_INTERP
        if (pt != 1) continue;
        u64 off = g64(ph + 8), va = g64(ph + 16), fsz = g64(ph + 32), msz = g64(ph + 40);
        if (fsz > msz || off + fsz > len || off + fsz < off || msz > (512ull << 20)) return UE_BAD;
        if (msz == 0) continue;
        if (va < lo) lo = va;
        if (va + msz > hi) hi = va + msz;
        total += msz;
    }
    if (lo == ~0ull || total > (512ull << 20)) return UE_BAD;
    u64 bias = 0;
    if (type == 3) { bias = UE_PIE_BASE - (lo & ~(VM_PAGE - 1)); }          // static-pie: the first page lands at UE_PIE_BASE
    else if (lo < VM_USER_BASE) return UE_RANGE;
    if (lo + bias < VM_USER_BASE || hi + bias + UE_BRK_MAX >= UE_MMAP_BASE || entry + bias < lo + bias || entry + bias >= hi + bias) return type == 3 ? UE_BAD : UE_RANGE;

    if (vm_space_new(&p->space) != 0) return UE_MEM;
    p->uid = uid; p->gid = gid; p->rng = seed; p->pid = 1;
    int rc = 0;
    u64 first_off = 0, first_va = 0; bool have_first = false;

    // pass 2: map and copy
    for (u32 i = 0; i < phnum && !rc; i++) {
        const u8 *ph = elf + phoff + (u64)i * phentsz;
        if (g32(ph) != 1) continue;
        u64 off = g64(ph + 8), va = g64(ph + 16) + bias, fsz = g64(ph + 32), msz = g64(ph + 40);
        if (msz == 0) continue;
        if (!have_first) { have_first = true; first_off = off; first_va = va; }
        for (u64 pg = va & ~(VM_PAGE - 1); pg < ALIGN_UP(va + msz, VM_PAGE); pg += VM_PAGE) {
            if (vm_translate(&p->space, pg, NULL, NULL)) continue;           // a page shared with the previous segment is already there
            if (vm_map_anon(&p->space, pg, VM_PAGE, VM_W | VM_X)) { rc = UE_MEM; break; }
            p->total_pages++;
        }
        if (!rc && fsz && vm_copy_to_user(&p->space, va, elf + off, fsz)) rc = UE_BAD;
    }
    if (rc) { vm_space_free(&p->space); return rc; }
    p->entry = entry + bias;
    p->brk_start = p->brk = ALIGN_UP(hi + bias, VM_PAGE);
    p->mmap_next = UE_MMAP_BASE;
    u64 phdr_va = have_first ? first_va - first_off + phoff : 0;

    // the stack
    u64 stack_lo = UE_STACK_TOP - UE_STACK_SIZE;
    if (vm_map_anon(&p->space, stack_lo, UE_STACK_SIZE, VM_W)) { vm_space_free(&p->space); return UE_MEM; }
    p->total_pages += UE_STACK_SIZE / VM_PAGE;

    int argc = 0, envc = 0;
    while (argv && argv[argc]) argc++;
    while (envp && envp[envc]) envc++;
    u64 strs = 0;                                                            // bytes of strings
    for (int i = 0; i < argc; i++) strs += k_strlen(argv[i]) + 1;
    for (int i = 0; i < envc; i++) strs += k_strlen(envp[i]) + 1;
    static const char plat[] = "x86_64";
    strs += sizeof plat + 16;                                                // platform string and AT_RANDOM bytes
    if (strs > (UE_STACK_SIZE / 2) || argc > 4096 || envc > 4096) { vm_space_free(&p->space); return UE_BAD; }
    u64 top = UE_STACK_TOP;
    u64 str_base = top - ALIGN_UP(strs, 16);
    u64 cur = str_base;
    u64 argp[argc + 1], envpp[envc + 1];                                     // user addresses of the strings
    for (int i = 0; i < argc; i++) { argp[i] = cur; vm_copy_to_user(&p->space, cur, argv[i], k_strlen(argv[i]) + 1); cur += k_strlen(argv[i]) + 1; }
    for (int i = 0; i < envc; i++) { envpp[i] = cur; vm_copy_to_user(&p->space, cur, envp[i], k_strlen(envp[i]) + 1); cur += k_strlen(envp[i]) + 1; }
    u64 plat_va = cur; vm_copy_to_user(&p->space, cur, plat, sizeof plat); cur += sizeof plat;
    u64 rand_va = cur; { u8 rb[16]; for (int i = 0; i < 16; i += 8) { u64 r = rnd(&p->rng); k_memcpy(rb + i, &r, 8); } vm_copy_to_user(&p->space, cur, rb, 16); }

    struct { u64 k, v; } aux[] = {
        { 3, phdr_va }, { 4, 56 }, { 5, phnum }, { 6, VM_PAGE }, { 9, p->entry }, { 11, uid }, { 12, uid }, { 13, gid }, { 14, gid },
        { 15, plat_va }, { 23, 0 }, { 25, rand_va }, { 0, 0 } };
    u64 naux = sizeof aux / sizeof *aux;
    u64 words = 1 + (u64)(argc + 1) + (u64)(envc + 1) + naux * 2;
    u64 sp = (str_base - words * 8) & ~15ull;                                // 16-byte aligned at argc, as the ABI wants at entry
    u64 w = sp;
    u64 v = (u64)argc; vm_copy_to_user(&p->space, w, &v, 8); w += 8;
    for (int i = 0; i < argc; i++) { vm_copy_to_user(&p->space, w, &argp[i], 8); w += 8; }
    v = 0; vm_copy_to_user(&p->space, w, &v, 8); w += 8;
    for (int i = 0; i < envc; i++) { vm_copy_to_user(&p->space, w, &envpp[i], 8); w += 8; }
    vm_copy_to_user(&p->space, w, &v, 8); w += 8;
    for (u64 i = 0; i < naux; i++) { vm_copy_to_user(&p->space, w, &aux[i].k, 8); w += 8; vm_copy_to_user(&p->space, w, &aux[i].v, 8); w += 8; }
    p->sp = sp;
    for (int i = 0; i < 3; i++) p->fd[i].kind = 1;                           // stdin, stdout, stderr: the console
    return 0;
}

void uexec_free(uproc_t *p) { vm_space_free(&p->space); }

#endif   // __x86_64__
