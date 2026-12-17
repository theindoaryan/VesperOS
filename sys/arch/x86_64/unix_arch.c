// SPDX-License-Identifier: BSD-3-Clause
// x86_64 side of the Unix process model: SYSCALL setup, the values uentry.S switches on, FPU/SSE state, FS base
#include "../../include/types.h"
#include "../../kernel/vm.h"
#include "traps.h"

extern u64 unix_kcr3, unix_ucr3, unix_ktop, unix_mode;
extern char uent_stack_top[];
extern void unix_syscall_entry(void);
extern void unix_task_first(void);
extern u64 boot_pdpt[512];
void arch_set_kernel_stack(u64 top);                    // traps.c: TSS.rsp0

static void wrmsr(u32 msr, u64 v) { __asm__ volatile ("wrmsr" :: "c"(msr), "a"((u32)v), "d"((u32)(v >> 32)) : "memory"); }
static u64 rdmsr(u32 msr) { u32 lo, hi; __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr)); return ((u64)hi << 32) | lo; }

void arch_unix_init(void) {
    u64 cr3; __asm__ volatile ("movq %%cr3, %0" : "=r"(cr3));
    unix_kcr3 = cr3 & ~0xFFFull;
    { u64 *pd0 = (u64 *)(uptr)(boot_pdpt[0] & ~0xFFFull); vm_set_kernel_low(pd0[0], pd0[1]); }        // the first 4 MiB: shared, supervisor-only, in every process's page tables
    wrmsr(0xC0000080, rdmsr(0xC0000080) | 1);           // EFER.SCE
    wrmsr(0xC0000081, ((u64)0x18 << 48) | ((u64)0x08 << 32));
    wrmsr(0xC0000082, (u64)(uptr)unix_syscall_entry);   // LSTAR
    wrmsr(0xC0000084, 0x44700);                         // FMASK: IF, DF, TF, NT, AC off on entry
    arch_set_kernel_stack((u64)(uptr)uent_stack_top);   // exceptions out of ring 3 arrive on the static stack too
    unix_mode = 1;
}
// what the next return to ring 3 loads: the task's page tables and where its kernel stack ends
void arch_unix_set_current(u64 ucr3, u64 ktop, u64 fs_base) { unix_ucr3 = ucr3; unix_ktop = ktop; wrmsr(0xC0000100, fs_base); }
u64  arch_unix_kcr3(void) { return unix_kcr3; }
void arch_fx_save(void *p) { __asm__ volatile ("fxsave (%0)" :: "r"(p) : "memory"); }
void arch_fx_restore(const void *p) { __asm__ volatile ("fxrstor (%0)" :: "r"(p) : "memory"); }
// the stack a brand-new task starts on: six callee-saved slots and the return address that lands in unix_task_first, then the frame
u64 arch_unix_prepare_stack(u64 ktop, const trap_frame_t *tf) {
    u64 *sp = (u64 *)(uptr)(ktop - sizeof(trap_frame_t));
    *(trap_frame_t *)sp = *tf;
    sp -= 1; *sp = (u64)(uptr)unix_task_first;
    for (int i = 0; i < 6; i++) { sp -= 1; *sp = 0; }
    return (u64)(uptr)sp;
}
void arch_pause(void) { __asm__ volatile ("pause" ::: "memory"); }
