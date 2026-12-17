// SPDX-License-Identifier: BSD-3-Clause
// the Unix process layout of the page tables (kernel/vm.c): user memory from 0x400000, the kernel's first 4 MiB shared, fork's address-space copy
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../kernel/pmm.h"
#include "../kernel/vm.h"

static int n_pass, n_fail;
static void check(int ok, const char *w, int line) { if (ok) n_pass++; else { n_fail++; printf("  FAIL (line %d): %s\n", line, w); } }
#define CHECK(c) check(!!(c), #c, __LINE__)

int main(void) {
    enum { RAM = 64 << 20 };
    u8 *ram = calloc(1, RAM);
    vm_set_phys_base(ram);
    pmm_range_t r[] = { { 0, RAM } };
    pmm_init(r, 1);
    u64 fresh = pmm_free_frames();

    printf("[legacy layout is the default]\n");
    CHECK(VM_USER_BASE == 0x8000000000ull);

    printf("[switching to the Unix layout]\n");
    vm_set_kernel_low(0x156003ull, 0x200083ull);
    CHECK(VM_USER_BASE == 0x400000ull);
    vm_space_t a, b;
    CHECK(vm_space_new(&a) == 0 && fresh - pmm_free_frames() == 3);                       // PML4, PDPT and PD: slot 0 is the process's own
    CHECK(vm_map_anon(&a, 0x400000, 3 * 4096, VM_W) == 0);                                // a static non-PIE executable's first page
    CHECK(vm_map_anon(&a, 0x3FF000, 4096, VM_W) != 0);                                    // below it is the kernel's: refused
    CHECK(vm_map_anon(&a, 0x1000, 4096, VM_W) != 0);
    CHECK(vm_map_anon(&a, 0x7FFFFFFFE000ull, 4096, VM_W) == 0);                           // the stack end of the same space
    CHECK(vm_copy_to_user(&a, 0x400010, "hello", 6) == 0);
    char buf[8] = { 0 };
    CHECK(vm_copy_from_user(&a, buf, 0x400010, 6) == 0 && !strcmp(buf, "hello"));
    CHECK(vm_copy_from_user(&a, buf, 0x1000, 4) != 0);                                    // the shared low region is not readable as user memory

    printf("[fork: a private copy of every page]\n");
    CHECK(vm_space_clone(&a, &b) == 0);
    memset(buf, 0, sizeof buf);
    CHECK(vm_copy_from_user(&b, buf, 0x400010, 6) == 0 && !strcmp(buf, "hello"));
    CHECK(vm_copy_to_user(&a, 0x400010, "HELLO", 6) == 0);
    CHECK(vm_copy_from_user(&b, buf, 0x400010, 6) == 0 && !strcmp(buf, "hello"));          // the child still has the old bytes
    CHECK(vm_pages_used(&a) == vm_pages_used(&b));

    printf("[nothing leaks]\n");
    vm_space_free(&a); vm_space_free(&b);
    CHECK(pmm_free_frames() == fresh);

    printf("[a copy that runs out of memory gives everything back]\n");
    CHECK(vm_space_new(&a) == 0 && vm_map_anon(&a, 0x400000, 200 * 4096, VM_W) == 0);
    pmm_range_t tiny[] = { { 0x1000000, 20 * 4096 } };
    u64 before = pmm_free_frames(); (void)before;
    vm_space_free(&a);
    pmm_init(tiny, 1);
    CHECK(vm_space_new(&a) == 0);
    CHECK(vm_map_anon(&a, 0x400000, 30 * 4096, VM_W) != 0);                                // does not fit: everything is given back
    vm_space_free(&a);
    CHECK(pmm_free_frames() == 20);

    free(ram);
    printf("\n%d checks passed, %d failed\n", n_pass, n_fail);
    return n_fail ? 1 : 0;
}
