// SPDX-License-Identifier: BSD-3-Clause
// virtual terminals (Alt+F1..F4): a screen each, an ANSI subset on output, a termios line discipline on input
#ifndef VESPEROS_TTY_H
#define VESPEROS_TTY_H
#include "../include/types.h"
#include "vm.h"
#define NVT 4
void tty_init(void);
void tty_poll(void);                                          // moves typed characters into the line disciplines and wakes readers
long tty_read(int vt, u8 *buf, u32 n);                        // sleeps until there is input; 0 = end of file (Ctrl-D)
long tty_write(int vt, const u8 *buf, u32 n);
int  tty_ioctl(int vt, u64 req, u64 arg, vm_space_t *sp);     // TCGETS TCSETS* TIOCGWINSZ TIOCSPGRP TIOCGPGRP VT_ACTIVATE; 0 or -errno
void tty_switch(int vt);
int  tty_active(void);
void tty_set_fg(int vt, int pid);
#endif
