// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_HWIO_H
#define VESPEROS_HWIO_H
#include "../include/types.h"

// helpers shared by the storage drivers: mmio, ms clock, bounded wait
// all hardware access goes through here so host tests can swap in a simulated controller
//   hw_write32() register write, hooked by the simulator
//   hw_spin()    called in every poll loop so the fake device can progress
//   net_time_ms  fake clock in tests so timeouts are fast
// in the kernel: volatile store, pause, PIT clock

u32 net_time_ms(void);                      // net/nettime.c: PIT channel 0, must be read at least every ~50 ms
static inline u32 hw_now_ms(void) { return net_time_ms(); }

#ifdef HOST_TEST
void hw_spin(void);
void hw_write32(volatile void *addr, u32 v);
#else
static inline void hw_spin(void) { __asm__ volatile ("pause" ::: "memory"); }
static inline void hw_write32(volatile void *addr, u32 v) { *(volatile u32 *)addr = v; }
#endif
static inline u32 hw_read32(volatile void *addr) { return *(volatile u32 *)addr; }

// compiler barrier: dma structure stores must finish before the doorbell write
#define hw_mb() __asm__ volatile ("" ::: "memory")

// polls cond until true or ms pass, 1 = true, 0 = timeout
// reads the clock every iteration, the PIT clock loses time if unread for ~50 ms
#define HW_WAIT(cond, ms) ({                                      \
        u32 _t0 = hw_now_ms(); int _ok = 0;                       \
        for (;;) {                                                \
            if (cond) { _ok = 1; break; }                         \
            if ((u32)(hw_now_ms() - _t0) >= (u32)(ms)) break;     \
            hw_spin();                                            \
        }                                                         \
        _ok; })

#endif
