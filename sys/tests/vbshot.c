// SPDX-License-Identifier: BSD-3-Clause
// renders the VesperBoot menu with the real UI code into a PPM (host): make test-vb writes build/vb-menu.png
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../boot/common/vb.h"
int main(int argc, char **argv) {
    u32 W = argc > 2 ? (u32)atoi(argv[2]) : 1024, H = argc > 3 ? (u32)atoi(argv[3]) : 768;
    u32 *px = calloc(W * H, 4);
    vb_plat_t p; memset(&p, 0, sizeof p);
    p.fb = (u8 *)px; p.pitch = W * 4; p.w = W; p.h = H; p.rpos = 16; p.gpos = 8; p.bpos = 0;
    vb_config_t c; vb_conf_defaults(&c);
    vb_conf_parse(&c, "timeout=\"5\"\ndefault=\"1\"\nentry1_title=\"VesperOS 1 Aether (0.10) - x86_64 64-bit\"\nentry1_kernel=\"/BOOT/vesperkrnl/vesperkrnl\"\n"
                      "entry2_title=\"VesperOS 1 Aether (0.10) - i686 32-bit (fallback)\"\nentry2_kernel=\"/BOOT/vesperkrnl/vesperkrnl-fallback\"\nentry2_args=\"verbose\"\n");
    vb_draw_menu(&p, &c, 0, 4, "");
    FILE *f = fopen(argv[1], "wb"); fprintf(f, "P6\n%u %u\n255\n", W, H);
    for (u32 i = 0; i < W * H; i++) { fputc(px[i] >> 16, f); fputc(px[i] >> 8, f); fputc(px[i], f); }
    fclose(f); return 0;
}
