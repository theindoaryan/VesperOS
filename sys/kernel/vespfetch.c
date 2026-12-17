// SPDX-License-Identifier: BSD-3-Clause
// vespfetch: one screen of facts about the running system (kernel shell built-in; usr.bin/vespfetch is the Ring 3 program)
#include "../include/version.h"
#include "../include/arch.h"
#include "vga.h"
#include "pmm.h"
#include "cpuid.h"
#include "athenalibc.h"
#include "string.h"
extern u32 net_time_ms(void);

void vespfetch_main(void) {
    char l[120], brand[49] = "";
    cpuid_brand(brand);
    u32 s = net_time_ms() / 1000;
    vga_puts_col("\n  " VESPER_OS_FULLNAME "\n", VGA_WHITE, VGA_BLACK);
    k_snprintf(l, sizeof l, "  kernel   %s %s (%s)\n", VESPER_KERNEL_NAME, VESPER_KERNEL_TAG, VESPER_ARCH); vga_puts(l);
    k_snprintf(l, sizeof l, "  cpu      %s\n", brand[0] ? brand : "unknown"); vga_puts(l);
    k_snprintf(l, sizeof l, "  memory   %u MiB free of %u MiB\n", (u32)((pmm_free_frames() * PMM_PAGE) >> 20), (u32)((pmm_total_frames() * PMM_PAGE) >> 20)); vga_puts(l);
    k_snprintf(l, sizeof l, "  uptime   %u min %u s\n\n", s / 60, s % 60); vga_puts(l);
}
