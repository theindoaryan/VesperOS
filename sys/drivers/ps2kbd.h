// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_PS2KBD_H
#define VESPEROS_PS2KBD_H
#include "../include/types.h"

void ps2kbd_init(void);
char ps2kbd_poll(void);
int  ps2kbd_module_init(void);
void ps2kbd_module_exit(void);

void ps2kbd_set_cursor_keys(bool on);                    // ANSI cursor-key sequences without the rest of Unix mode (the pager uses this)
void ps2kbd_set_unix_keys(bool on, void (*hook)(int));   // Unix mode: Ctrl codes, ANSI cursor keys, Alt+F1..F4 -> hook(0..3)
#endif
