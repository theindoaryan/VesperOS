// SPDX-License-Identifier: BSD-3-Clause
// Copyright (C) 2026 the VesperOS project authors
#ifndef VESPEROS_XHCI_H
#define VESPEROS_XHCI_H
#include "../include/types.h"

// xHCI driver: the usb2/3 controllers on modern boards (ASRock B550 has several), polled, no interrupts
// - takes the controller over from the firmware first (needed on UEFI), then resets it
// - drives every xHCI controller it finds, devices on root ports only (no hubs yet)
// - hid keyboards and mice: boot keyboard interface, or any keyboard report descriptor, plus boot mice
// - composite devices (2.4 GHz dongles, gaming keyboards) are fine, only the typing interface is claimed
// - hot plug: a keyboard or dongle plugged in later is picked up, an unplugged one is dropped
// - 32 and 64 byte contexts

int  xhci_module_init(void);
void xhci_module_exit(void);
void xhci_enumerate(void);              // first scan after boot, waits a moment for devices to show up
void xhci_poll(void);                   // events, hot plug, key repeat, call as often as possible
int  xhci_present(void);                // 1 if any controller is running
int  xhci_hid_count(void);              // endpoints being read right now
void xhci_diag_lines(void (*printer)(const char *line));   // controller summary + where bring-up failed

// lsusb: one line per attached device, 0 when idx is past the last one
int  xhci_dev_line(int idx, char *out, int max);
// lsusb -v: descriptors in hex, returns 0 when idx is past the last device
int  xhci_dev_dump(int idx, void (*printer)(const char *line));

#endif
