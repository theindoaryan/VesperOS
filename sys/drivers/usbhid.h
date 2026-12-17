// SPDX-License-Identifier: BSD-3-Clause
// Copyright (C) 2026 the VesperOS project authors
#ifndef VESPEROS_USBHID_H
#define VESPEROS_USBHID_H
#include "../include/types.h"

// usb hid helpers shared by the xhci and uhci drivers, no hardware access in here
// - walks a configuration descriptor and lists the hid interfaces
// - reads a hid report descriptor and finds where the keys are
// - turns keyboard reports into characters (shift, caps lock, ctrl, keypad, key repeat)

#define USBHID_MAX_IFACES 8

typedef struct {
    u8  number;         // bInterfaceNumber
    u8  cls;            // bInterfaceClass
    u8  subclass;       // 1 = boot interface
    u8  protocol;       // 1 = keyboard, 2 = mouse (boot interfaces)
    u8  ep_addr;        // interrupt IN endpoint, 0 = none
    u16 ep_mps;         // raw wMaxPacketSize
    u8  ep_interval;    // raw bInterval
    u16 report_len;     // report descriptor length from the hid descriptor, 0 = unknown
} usbhid_iface_t;

// fills out[] with every interface of alternate setting 0, returns how many
// non-hid interfaces are listed too (cls tells them apart), ep_addr stays 0 if they have no interrupt IN endpoint
int usbhid_parse_config(const u8 *cfg, u16 len, usbhid_iface_t *out, int max);

// where the bits of a keyboard input report live
typedef struct {
    u8  report_id;      // 0 = reports carry no id byte
    u16 mod_bit;        // 8 modifier bits, 0xFFFF = none
    u16 arr_bit;        // key array start
    u8  arr_size;       // bits per array entry, 0 = no array
    u8  arr_count;      // entries in the array
    s16 arr_base;       // usage = entry + arr_base
    u16 map_bit;        // key bitmap start
    u16 map_first;      // usage of the first bitmap bit
    u16 map_count;      // bitmap length in bits, 0 = no bitmap
} usbhid_kbd_layout_t;

void usbhid_boot_layout(usbhid_kbd_layout_t *l);                                  // 8-byte boot keyboard report
int  usbhid_parse_report_desc(const u8 *d, u16 len, usbhid_kbd_layout_t *l);     // 1 = found a keyboard

// ms of delay before a held key repeats, and between repeats
#define USBHID_REPEAT_DELAY_MS 500
#define USBHID_REPEAT_RATE_MS  40

typedef struct {
    usbhid_kbd_layout_t lay;
    u8  down[32];       // bitmap of usages currently held
    u8  caps;           // caps lock state
    u8  num;            // num lock state, starts on
    u8  rep_on;         // a key is waiting to repeat
    u8  rep_usage;      // the held key that repeats
    char rep_char;
    u32 rep_next;       // ms when the next repeat is due
    u32 rep_stop;       // ms when repeating gives up
} usbhid_kbd_t;

extern void (*usbhid_vt_hook)(int n);
extern int usbhid_cursor_keys;     // see usbhid.c
void usbhid_kbd_init(usbhid_kbd_t *k, const usbhid_kbd_layout_t *l);
// one input report, calls emit() for every new key press, now_ms starts the repeat timer
void usbhid_kbd_report(usbhid_kbd_t *k, const u8 *rep, u16 len, u32 now_ms, void (*emit)(char c));
// call often, emits repeats for a held key
void usbhid_kbd_tick(usbhid_kbd_t *k, u32 now_ms, void (*emit)(char c));

// xhci endpoint context Interval field (2^n * 125us) for an interrupt endpoint
// speed is the xhci port speed id: 1 full, 2 low, 3 high, 4 super, 5 super+
u8 usbhid_xhci_interval(u8 speed, u8 b_interval);

#endif
