// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_POWER_H
#define VESPEROS_POWER_H
// shutdown paths: commit the root volume, tell NVMe controllers to flush, then act. See shutdown(8).
void power_prepare(void);                          // sync + device flush, safe to call twice
void power_halt(void) __attribute__((noreturn));   // stops the CPU, the machine stays on
void power_off(void) __attribute__((noreturn));    // switches the machine off where the firmware offers a way we know; otherwise halts
void power_reboot(void) __attribute__((noreturn)); // keyboard-controller reset, then a triple fault if that did not work
#endif
