// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_HID_H
#define VESPEROS_HID_H
#include "../include/types.h"

typedef enum { HID_KEYBOARD, HID_MOUSE } hid_type_t;

typedef struct hid_device {
    char        name[32];
    hid_type_t  type;
    bool        active;
    struct hid_device *next;
} hid_device_t;

void hid_core_init(void);
hid_device_t *hid_register(const char *name, hid_type_t type);
void hid_unregister(hid_device_t *d);      // device unplugged, its slot is reused
void hid_poll_all(void);
void hid_set_cursor_keys(bool on);   // arrows/Home/End/PageUp/PageDown as ESC [ ... sequences, on both PS/2 and USB keyboards
char hid_getchar(void);
const void *hid_mouse_state(void);
int hid_device_count(void);
void hid_list(void (*printer)(const char *line));

void hid_push_key(char c);
void hid_push_mouse_packet(s8 dx, s8 dy, bool l, bool r, bool m);

#endif
