// SPDX-License-Identifier: BSD-3-Clause
// The kernel functions a loadable module may call. A module that needs something else is refused with "unresolved symbol", so this
// list is the module ABI: add a line when a converted driver needs one, and bump KMOD_ABI if the meaning of an existing one changes.
#include "kmod.h"
#include "string.h"
#include "vga.h"
#include "debug.h"
#include "heap_api.h"
#include "../include/mmio.h"
#include "../drivers/pci.h"
extern u32 net_time_ms(void);
#define S(x) { #x, (void *)(x) }
const ksym_t ksyms[] = {
    S(vga_puts), S(vga_putc), S(vga_put_dec), S(vga_puts_col), S(dbg_puts),
    S(k_strlen), S(k_strcmp), S(k_strncmp), S(k_strcpy), S(k_strcat), S(k_streq), S(k_memcpy), S(k_memset), S(k_itoa),
    S(malloc), S(free), S(net_time_ms), S(mmio_map),
    S(pci_scan), S(pci_config_read32), S(pci_config_read16), S(pci_config_write16), S(pci_device_count), S(pci_device_at),
};
const int ksyms_count = (int)(sizeof ksyms / sizeof ksyms[0]);
