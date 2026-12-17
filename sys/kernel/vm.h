// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_VM_H
#define VESPEROS_VM_H
#include "../include/types.h"

// user address spaces on x86_64 (4-level paging). The kernel keeps its identity map of 0..4 GiB in PML4 slot 0 (supervisor only, ring 3
// cannot touch it) and every space shares it, so the kernel keeps working after a CR3 switch. User memory lives from 512 GiB up
// (PML4 slot 1 and above), which is why a user program must be linked at 0x80_0000_0000 or higher, or be position independent.
// Page tables are ordinary frames from the physical memory manager.

extern u64 vm_user_base_v;
#define VM_USER_BASE  vm_user_base_v     // the first user address. Legacy layout (the kernel's whole identity map in PML4 slot 0): 512 GiB, 0x8000000000.
                                         // Unix layout (vm_set_kernel_low, arch/x86_64/uentry.S): 4 MiB, 0x400000 - below it only the kernel's code and the CPU tables,
                                         // shared and supervisor-only - so static non-PIE Linux executables, which link at 0x400000, load as they are.
#define VM_USER_TOP   0x00007FFFFFFFF000ull          // end of the lower half
#define VM_PAGE       4096ull

#define VM_W   0x2                                    // writable
#define VM_X   0x4                                    // executable (no NX bit is set today: every user page can execute, see docs)

typedef struct { u64 pml4; } vm_space_t;               // physical address of the PML4

// where physical memory is visible. The kernel is identity mapped (NULL, the default); host tests give a buffer standing in for RAM
void  vm_set_phys_base(void *base);
void *vm_phys(u64 pa);

// what PML4 slot 0 of a new space points to: the kernel's own PDPT. Set by the architecture code at boot (host tests set a dummy)
void  vm_set_kernel_entry(u64 pml4_entry0);      // legacy single-program layout: PML4 slot 0 is the whole kernel identity map
void  vm_set_kernel_low(u64 pd_entry0, u64 pd_entry1);   // Unix layout: only the first 4 MiB of it are shared (see arch/x86_64/uentry.S)
int   vm_space_clone(const vm_space_t *src, vm_space_t *dst);   // fork: a private copy of every user page (Unix layout)

int   vm_space_new(vm_space_t *sp);                    // 0, -1 no memory
void  vm_space_free(vm_space_t *sp);                   // frees every user page and table
int   vm_map(vm_space_t *sp, u64 va, u64 pa, u32 flags);          // maps one page (user, present). 0, -1 no memory, -2 bad address, -3 already mapped
int   vm_map_anon(vm_space_t *sp, u64 va, u64 len, u32 flags);    // fresh zeroed pages for [va, va+len), partly done mappings stay (space_free cleans up)
int   vm_unmap(vm_space_t *sp, u64 va, u64 len);                  // frees the frames of mapped pages in the range; unmapped ones are skipped
bool  vm_translate(const vm_space_t *sp, u64 va, u64 *pa, u32 *flags);
bool  vm_range_ok(const vm_space_t *sp, u64 va, u64 len, bool need_write);   // every page of the range is mapped (and writable)
int   vm_copy_to_user(vm_space_t *sp, u64 va, const void *src, u64 len);     // 0, -1 fault (nothing past the first bad page is written)
int   vm_copy_from_user(const vm_space_t *sp, void *dst, u64 va, u64 len);
int   vm_strncpy_from_user(const vm_space_t *sp, char *dst, u64 va, u64 max);  // length (without the NUL), -1 fault, -2 too long
u64   vm_pages_used(const vm_space_t *sp);
#endif
