// SPDX-License-Identifier: BSD-3-Clause
// 64-bit only: paging and 64-bit arithmetic, and the 32-bit kernel has no libgcc for the latter
#if defined(__x86_64__)
#include "vm.h"
#include "pmm.h"
#include "string.h"

#define P_PRESENT 0x1ull
#define P_WRITE   0x2ull
#define P_USER    0x4ull
#define ADDR_MASK 0x000FFFFFFFFFF000ull

static u8 *phys_base;                       // NULL: identity
u64 vm_user_base_v = 0x0000008000000000ull;
static u64 kernel_entry0;
static u64 klow[2];
static bool unix_layout;

void  vm_set_phys_base(void *b) { phys_base = b; }
void *vm_phys(u64 pa) { return phys_base ? (void *)(phys_base + pa) : (void *)(uptr)pa; }
void  vm_set_kernel_entry(u64 e) { kernel_entry0 = e; }
void  vm_set_kernel_low(u64 e0, u64 e1) { klow[0] = e0; klow[1] = e1; unix_layout = true; vm_user_base_v = 0x0000000000400000ull; }

static u64 *table(u64 pa) { return (u64 *)vm_phys(pa); }
static u64 new_table(void) { u64 pa = pmm_alloc(); if (pa) k_memset(vm_phys(pa), 0, VM_PAGE); return pa; }
static bool user_va_ok(u64 va) { return va >= VM_USER_BASE && va < VM_USER_TOP && !(va & (VM_PAGE - 1)); }

int vm_space_new(vm_space_t *sp) {
    u64 pml4 = new_table();
    if (!pml4) return -1;
    if (!unix_layout) {
        table(pml4)[0] = kernel_entry0;                  // the kernel's identity map (no U bit: ring 3 cannot use it)
        sp->pml4 = pml4;
        return 0;
    }
    u64 pdpt = new_table(), pd = new_table();            // Unix layout: slot 0 is the process's own, with the kernel's first 4 MiB in its first two PD entries
    if (!pdpt || !pd) { if (pdpt) pmm_free(pdpt); if (pd) pmm_free(pd); pmm_free(pml4); return -1; }
    table(pml4)[0] = pdpt | P_PRESENT | P_WRITE | P_USER;
    table(pdpt)[0] = pd | P_PRESENT | P_WRITE | P_USER;
    table(pd)[0] = klow[0];                              // no U bit: ring 3 cannot touch them
    table(pd)[1] = klow[1];
    sp->pml4 = pml4;
    return 0;
}

// walks to the PTE for va. create: builds missing tables. returns a pointer to the PTE or NULL
static u64 *walk(const vm_space_t *sp, u64 va, bool create, int *err) {
    u64 *t = table(sp->pml4);
    for (int level = 3; level >= 1; level--) {
        u64 *e = &t[(va >> (12 + 9 * level)) & 511];
        if (!(*e & P_PRESENT)) {
            if (!create) return NULL;
            u64 n = new_table();
            if (!n) { if (err) *err = -1; return NULL; }
            *e = n | P_PRESENT | P_WRITE | P_USER;       // upper levels allow everything; the leaf decides
        }
        t = table(*e & ADDR_MASK);
    }
    return &t[(va >> 12) & 511];
}

int vm_map(vm_space_t *sp, u64 va, u64 pa, u32 flags) {
    if (!user_va_ok(va)) return -2;
    int err = 0;
    u64 *pte = walk(sp, va, true, &err);
    if (!pte) return err ? err : -1;
    if (*pte & P_PRESENT) return -3;
    *pte = (pa & ADDR_MASK) | P_PRESENT | P_USER | ((flags & VM_W) ? P_WRITE : 0);
    return 0;
}

int vm_map_anon(vm_space_t *sp, u64 va, u64 len, u32 flags) {
    u64 a = va & ~(VM_PAGE - 1), b = (va + len + VM_PAGE - 1) & ~(VM_PAGE - 1);
    for (u64 p = a; p < b; p += VM_PAGE) {
        u64 pa = pmm_alloc();
        if (!pa) return -1;
        k_memset(vm_phys(pa), 0, VM_PAGE);
        int r = vm_map(sp, p, pa, flags);
        if (r) { pmm_free(pa); return r; }
    }
    return 0;
}

int vm_unmap(vm_space_t *sp, u64 va, u64 len) {
    u64 a = va & ~(VM_PAGE - 1), b = (va + len + VM_PAGE - 1) & ~(VM_PAGE - 1);
    for (u64 p = a; p < b; p += VM_PAGE) {
        if (!user_va_ok(p)) continue;
        u64 *pte = walk(sp, p, false, NULL);
        if (pte && (*pte & P_PRESENT)) { pmm_free(*pte & ADDR_MASK); *pte = 0; }
    }
    return 0;
}

bool vm_translate(const vm_space_t *sp, u64 va, u64 *pa, u32 *flags) {
    if (va < VM_USER_BASE || va >= VM_USER_TOP + VM_PAGE) return false;
    u64 *pte = walk(sp, va & ~(VM_PAGE - 1), false, NULL);
    if (!pte || !(*pte & P_PRESENT) || !(*pte & P_USER)) return false;
    if (pa) *pa = (*pte & ADDR_MASK) | (va & (VM_PAGE - 1));
    if (flags) *flags = (*pte & P_WRITE) ? VM_W : 0;
    return true;
}

bool vm_range_ok(const vm_space_t *sp, u64 va, u64 len, bool need_write) {
    if (len == 0) return true;
    if (va + len < va || va + len > VM_USER_TOP) return false;
    for (u64 p = va & ~(VM_PAGE - 1); p < va + len; p += VM_PAGE) {
        u32 f; if (!vm_translate(sp, p, NULL, &f)) return false;
        if (need_write && !(f & VM_W)) return false;
    }
    return true;
}

int vm_copy_to_user(vm_space_t *sp, u64 va, const void *src, u64 len) {
    if (!vm_range_ok(sp, va, len, true)) return -1;
    const u8 *s = src;
    while (len) {
        u64 pa; vm_translate(sp, va, &pa, NULL);
        u64 n = VM_PAGE - (va & (VM_PAGE - 1)); if (n > len) n = len;
        k_memcpy(vm_phys(pa), s, (size_t)n);
        va += n; s += n; len -= n;
    }
    return 0;
}

int vm_copy_from_user(const vm_space_t *sp, void *dst, u64 va, u64 len) {
    if (!vm_range_ok(sp, va, len, false)) return -1;
    u8 *d = dst;
    while (len) {
        u64 pa; vm_translate(sp, va, &pa, NULL);
        u64 n = VM_PAGE - (va & (VM_PAGE - 1)); if (n > len) n = len;
        k_memcpy(d, vm_phys(pa), (size_t)n);
        va += n; d += n; len -= n;
    }
    return 0;
}

int vm_strncpy_from_user(const vm_space_t *sp, char *dst, u64 va, u64 max) {
    for (u64 i = 0; i < max; i++) {
        u64 pa;
        if (!vm_translate(sp, va + i, &pa, NULL)) return -1;
        char c = *(char *)vm_phys(pa);
        dst[i] = c;
        if (!c) return (int)i;
    }
    return -2;
}

// frees everything below the PML4: user pages, then the tables, then the PML4 itself. Slot 0 (the kernel's) is never followed
static void free_level(u64 tpa, int level) {
    u64 *t = table(tpa);
    for (int i = 0; i < 512; i++) {
        if (!(t[i] & P_PRESENT)) continue;
        u64 pa = t[i] & ADDR_MASK;
        if (level > 1) free_level(pa, level - 1); else pmm_free(pa);
        if (level > 1) pmm_free(pa);
    }
}
void vm_space_free(vm_space_t *sp) {
    if (!sp->pml4) return;
    u64 *t = table(sp->pml4);
    if (unix_layout && (t[0] & P_PRESENT)) {                // slot 0: the PD's first two entries are the kernel's, never freed
        u64 pdpt = t[0] & ADDR_MASK; u64 *pp = table(pdpt);
        for (int j = 0; j < 512; j++) {
            if (!(pp[j] & P_PRESENT)) continue;
            u64 pd = pp[j] & ADDR_MASK;
            if (j == 0) { u64 *d = table(pd); for (int k = 2; k < 512; k++) if (d[k] & P_PRESENT) { u64 pt = d[k] & ADDR_MASK; free_level(pt, 1); pmm_free(pt); } }
            else free_level(pd, 2);
            pmm_free(pd);
        }
        pmm_free(pdpt);
    }
    for (int i = 1; i < 512; i++) if (t[i] & P_PRESENT) { u64 pa = t[i] & ADDR_MASK; free_level(pa, 3); pmm_free(pa); }
    pmm_free(sp->pml4);
    sp->pml4 = 0;
}

static u64 count_level(u64 tpa, int level) {
    u64 *t = table(tpa), n = 0;
    for (int i = 0; i < 512; i++) if (t[i] & P_PRESENT) n += level > 1 ? count_level(t[i] & ADDR_MASK, level - 1) : 1;
    return n;
}
u64 vm_pages_used(const vm_space_t *sp) {
    u64 *t = table(sp->pml4), n = 0;
    for (int i = 1; i < 512; i++) if (t[i] & P_PRESENT) n += count_level(t[i] & ADDR_MASK, 3);
    if (unix_layout && (t[0] & P_PRESENT)) {
        u64 *pp = table(t[0] & ADDR_MASK);
        for (int j = 0; j < 512; j++) {
            if (!(pp[j] & P_PRESENT)) continue;
            if (j) { n += count_level(pp[j] & ADDR_MASK, 2); continue; }
            u64 *d = table(pp[0] & ADDR_MASK);
            for (int k = 2; k < 512; k++) if (d[k] & P_PRESENT) n += count_level(d[k] & ADDR_MASK, 1);
        }
    }
    return n;
}

// copies every user leaf page of `src` into `dst` (fork). level 4 = PML4 ... 1 = PT; the kernel's shared PD entries (below VM_USER_BASE) are skipped
static int clone_rec(const u64 *st, int level, u64 va, vm_space_t *dst) {
    int shift = 12 + 9 * (level - 1);
    for (int i = 0; i < 512; i++) {
        u64 e = st[i]; if (!(e & P_PRESENT)) continue;
        u64 v = va | ((u64)i << shift);
        if (level == 4 && i >= 256) continue;
        if (level == 2 && v < VM_USER_BASE) continue;
        if (level > 1) { int r = clone_rec(table(e & ADDR_MASK), level - 1, v, dst); if (r) return r; continue; }
        u64 n = pmm_alloc(); if (!n) return -1;
        k_memcpy(table(n), table(e & ADDR_MASK), VM_PAGE);
        if (vm_map(dst, v, n, (e & P_WRITE) ? VM_W : 0)) { pmm_free(n); return -1; }
    }
    return 0;
}
int vm_space_clone(const vm_space_t *src, vm_space_t *dst) {
    if (vm_space_new(dst)) return -1;
    if (clone_rec(table(src->pml4), 4, 0, dst)) { vm_space_free(dst); return -1; }
    return 0;
}

#endif   // __x86_64__
