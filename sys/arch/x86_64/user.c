// SPDX-License-Identifier: BSD-3-Clause
// ring 3 for x86_64: SYSCALL/SYSRET setup, SSE for user code, the page-fault path of a user program, and the glue to run one
#include "../../include/types.h"
#include "../../kernel/uexec.h"
#include "../../kernel/syscall.h"
#include "../../kernel/pmm.h"
#include "../../kernel/vm.h"
#include "../../kernel/vga.h"
#include "../../kernel/multiboot2.h"
#include "../../kernel/debug.h"
#include "traps.h"

extern mb2_info_t g_mb2;
extern u64 boot_pml4[];
extern char ksys_stack_top[];
extern void syscall_entry(void);
extern int  user_enter(u64 entry, u64 user_sp, u64 pml4);
extern void user_leave(int status) __attribute__((noreturn));
void arch_set_kernel_stack(u64 top);                    // traps.c: TSS.rsp0

static uproc_t *cur;
static const usys_host_t *host;
static bool ready;

static void wrmsr(u32 msr, u64 v) { __asm__ volatile ("wrmsr" :: "c"(msr), "a"((u32)v), "d"((u32)(v >> 32)) : "memory"); }
static u64  rdmsr(u32 msr) { u32 lo, hi; __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr)); return ((u64)hi << 32) | lo; }

static void set_fs_base(u64 b) { wrmsr(0xC0000100, b); }

// called from syscall_entry on the kernel's syscall stack
long usys_entry_c(u64 num, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, u64 a6) {
    long r = usys_dispatch(cur, host, num, a1, a2, a3, a4, a5, a6);
    if (cur->exited) user_leave(cur->status);
    return r;
}

// a fault in ring 3 (page fault, #GP, #UD ...) ends the program, not the machine. called by exception_dispatch
int user_fault(trap_frame_t *f) {
    if (!cur) return 0;
    u64 cr2; __asm__ volatile ("mov %%cr2, %0" : "=r"(cr2));
    char l[120]; static const char h[] = "0123456789abcdef";
    int n = 0; const char *m = f->vector == 14 ? "segmentation fault" : (f->vector == 6 ? "illegal instruction" : "fault");
    while (*m) l[n++] = *m++;
    const char *at = " at rip=0x"; while (*at) l[n++] = *at++;
    for (int i = 15; i >= 0; i--) l[n++] = h[(f->rip >> (i * 4)) & 15];
    if (f->vector == 14) { const char *a = " address=0x"; while (*a) l[n++] = *a++; for (int i = 15; i >= 0; i--) l[n++] = h[(cr2 >> (i * 4)) & 15]; }
    l[n++] = '\n'; l[n] = 0;
    vga_puts_col(l, VGA_LIGHT_RED, VGA_BLACK); dbg_puts(l);
    cur->exited = true; cur->status = 139;                  // 128 + SIGSEGV, what a shell reports
    user_leave(139);
}

extern int (*mmio_is_ram)(u64 phys);
static int is_ram_2m(u64 pa) { for (u64 o = 0; o < 0x200000; o += 0x1000) if (pmm_is_ram(pa + o)) return 1; return 0; }
static bool mem_ready;
void arch_mem_init(void) {
    if (mem_ready) return;
    mem_ready = true;
    // the usable RAM regions, minus what the boot loader left for us: the installer's modules must not be handed out as free frames
    static pmm_range_t r[MB2_MAX_RAM + 2 * MB2_MAX_MODULES];
    int n = 0;
    for (int i = 0; i < g_mb2.nram; i++) { r[n].base = g_mb2.ram[i].base; r[n].len = g_mb2.ram[i].len; n++; }
    for (int m = 0; m < g_mb2.mod_count; m++) {
        u64 ms = g_mb2.mods[m].start & ~0xFFFull, me = ((u64)g_mb2.mods[m].end + 0xFFF) & ~0xFFFull;
        for (int i = 0; i < n; i++) {                                // cut [ms, me) out of region i
            u64 a = r[i].base, b = r[i].base + r[i].len;
            if (me <= a || ms >= b) continue;
            if (ms > a && me < b) { if (n < (int)(sizeof r / sizeof *r)) { r[n].base = me; r[n].len = b - me; n++; } r[i].len = ms - a; }      // the module is in the middle: two pieces
            else if (ms <= a && me >= b) r[i].len = 0;
            else if (ms <= a) { r[i].base = me; r[i].len = b - me; }
            else r[i].len = ms - a;
        }
    }
    pmm_init(r, n);
    mmio_is_ram = is_ram_2m;
}

void arch_user_init(void) {
    if (ready) return;
    arch_mem_init();
    vm_set_kernel_entry(boot_pml4[0]);
    u64 cr0, cr4;                                           // SSE for user programs (the kernel itself never uses it)
    __asm__ volatile ("mov %%cr0, %0" : "=r"(cr0)); cr0 = (cr0 & ~4ull) | 2ull; __asm__ volatile ("mov %0, %%cr0" :: "r"(cr0));
    __asm__ volatile ("mov %%cr4, %0" : "=r"(cr4)); cr4 |= (1ull << 9) | (1ull << 10); __asm__ volatile ("mov %0, %%cr4" :: "r"(cr4));
    wrmsr(0xC0000080, rdmsr(0xC0000080) | 1);               // EFER.SCE: SYSCALL/SYSRET
    wrmsr(0xC0000081, ((u64)0x18 << 48) | ((u64)0x08 << 32));    // STAR: SYSRET selectors from 0x18 (SS 0x20, CS 0x28), SYSCALL kernel CS 0x08
    wrmsr(0xC0000082, (u64)(uptr)syscall_entry);            // LSTAR
    wrmsr(0xC0000084, 0x44700);                             // FMASK: IF, DF, TF, NT and AC are cleared on entry
    arch_set_kernel_stack((u64)(uptr)ksys_stack_top);
    ready = true;
    dbg_puts("[user] ring 3 ready\n");
}

int arch_user_run(uproc_t *p, const usys_host_t *h) {
    arch_user_init();
    cur = p; host = h;
    set_fs_base(0);
    int st = user_enter(p->entry, p->sp, p->space.pml4);
    cur = NULL;
    return st;
}
u64 arch_user_free_frames(void) { return pmm_free_frames(); }
void arch_user_set_fs_hook(void (**hook)(u64)) { *hook = set_fs_base; }
