// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_ARCH_H
#define VESPEROS_ARCH_H
#include "types.h"

#if !defined(__x86_64__)
#  error "VesperOS 1 supports x86_64 only"
#endif
#define VESPER_ARCH       "x86_64"
#define VESPER_ARCH_BITS  64

// first thing in kernel_main(), installs IDT/GDT/TSS so faults print a register dump
void arch_early_init(void);

// raises a cpu exception on purpose to test the fault handler ('crashtest')
// no-op where there is no handler
void arch_crash_test(void);

// human-readable one-liner describing the active arch features
const char *arch_describe(void);
#endif
