// SPDX-License-Identifier: BSD-3-Clause
// hello.ko: the smallest module, and the template for the rest. Build: make modules   Load: kldload hello   See kldload(8).
#include "../kernel/kmod.h"
#include "../kernel/vga.h"

const char kmod_name[] = "hello";
const char kmod_desc[] = "example module: prints a line when loaded and unloaded";
const int  kmod_abi = KMOD_ABI;

static int times_loaded;                       // .bss
static const char *const greeting[] = { "hello from a loadable module", "(this text lives in the module, not the kernel)" };   // .data.rel.ro: needs R_X86_64_64

int kmod_init(void) {
    times_loaded++;
    vga_puts(greeting[0]); vga_puts("\n");
    vga_puts(greeting[1]); vga_puts("\n");
    return 0;
}
void kmod_exit(void) { vga_puts("goodbye from the module\n"); }
