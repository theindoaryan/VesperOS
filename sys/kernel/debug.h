// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_DEBUG_H
#define VESPEROS_DEBUG_H
#include "../include/types.h"

// debug output that works without a screen: qemu port 0xE9 and COM1
// no-op on hardware without a uart
void dbg_putc(char c);
void dbg_puts(const char *s);
void dbg_hex(u64 v, int digits);   // prints 0x + exactly `digits` hex digits
#endif
