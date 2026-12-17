// SPDX-License-Identifier: BSD-3-Clause
#include "power.h"
#include "vfs.h"
#include "vga.h"
#include "../include/io.h"
#include "../drivers/nvme.h"

void power_prepare(void) {
    vfs_sync();                       // anything not yet committed on the root volume
    nvme_shutdown_all();
}

void power_halt(void) {
    power_prepare();
    vga_puts("System halted.\n");
    for (;;) __asm__ volatile ("cli; hlt");
}

// There is no ACPI interpreter in vesperkrnl yet, so power-off uses the fixed ports of the common virtual machines (QEMU/Bochs,
// older Bochs, VirtualBox). On real hardware none of them does anything and the system ends up halted, which is safe to power off by hand.
void power_off(void) {
    power_prepare();
    vga_puts("Powering off...\n");
    outw(0x604, 0x2000);              // QEMU (q35 and newer), Bochs
    outw(0xB004, 0x2000);             // Bochs, old QEMU
    outw(0x4004, 0x3400);             // VirtualBox
    vga_puts("This machine cannot be switched off by software yet (no ACPI). It is safe to power it off now.\n");
    for (;;) __asm__ volatile ("cli; hlt");
}

void power_reboot(void) {
    power_prepare();
    u8 good = 0x02;
    for (int i = 0; i < 100000 && (good & 0x02); i++) good = inb(0x64);
    outb(0x64, 0xFE);                 // pulse the CPU reset line through the keyboard controller
    for (int i = 0; i < 1000000; i++) io_wait();
    struct { u16 limit; u64 base; } __attribute__((packed)) idt = { 0, 0 };
    __asm__ volatile ("lidt %0; int3" :: "m"(idt));      // empty IDT: the next exception cannot be handled, the CPU resets
    for (;;) __asm__ volatile ("cli; hlt");
}
